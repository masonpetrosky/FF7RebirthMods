"""Frame-time test of the installed mods at one spot: perf_session.py OUT_DIR [--segment S] [--rounds N] [--profile S]

Start it with the game in front, the party standing still at the spot to test and hands off the controls. It records
PresentMon (frame time, GPU busy, CPU busy) for the whole run and nvidia-smi once a second, and switches the mods that
have a hotkey off and on in turn, each for S seconds (A/B/A, N rounds):
  F7  NPC Motion's motion-vector fix   F8  Vegetation and Hair Fix   F6  its soft edges
  Delete  the ray tracing's sun shadows (FF7RebirthRayTracing; switched off, the game's own shadows)
  Insert  the ray tracing's AO (switched off, the game's own AO)
  F2  the ray tracing's ambient light and with it its reflections (switched off: the game's): only with --only 8
  F17 the ray tracing's reflections (stage 6; ReflectionsKey in its test sessions' ini, a key no keyboard here has;
      switched off: the game's own reflections, with our ambient light on): only with --only 9
(Switch 1, Shader Injector, stays in the list so the numbers keep their meaning, but the game no longer has it
(removed 2026-11-08), and its key, Delete, is the ray tracing's now: switch 6.)
Then it samples the game's busiest CPU threads for --profile seconds with build/cpu_sampler.exe, and with
--profile-off again with the first tested switch off (where the CPU time goes with and without it). At the start it
takes a ReShade screenshot (M6, Page Down) of the measured view.

Keys only ever go to the game: each one waits until the game is in front. A mod that was switched off is always
switched back on, waiting up to 10 minutes for the game to come back to the front (and saying so if it cannot).
The keys must match the installed ini files (see CLAUDE.md "Keys already taken").

Writes OUT_DIR/presentmon.csv, gpu.csv, timeline.json and cpu_*.tsv (and gpu_timer.csv: this run's lines of the GPU
timer add-on's log, if it is installed; see tools/native/gpu_timer.cpp), then prints tools/cpu_tools/perf_report.py's table.
Needs PresentMon 2.6.1 in Documents\\Tools\\PresentMon (runs without elevation for the user's own game).
"""

import argparse
import ctypes
import json
import os
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PRESENTMON = os.path.join(ROOT, "..", "..", "Tools", "PresentMon", "2.6.1", "PresentMon-2.6.1-x64.exe")
SAMPLER = os.path.join(ROOT, "build", "cpu_sampler.exe")
GAME_DIR = r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64"
GAME = os.environ.get("PERF_SESSION_EXE", "ff7rebirth_.exe")  # another exe only for testing this script
SESSION = "FF7RebirthModsPerf"

# label, virtual key, extended key (for the scan code)
SWITCHES = [
    ("Shader Injector", None, False),  # was Delete; removed from the game 2026-11-08 (Delete is switch 6 now)
    ("NPC Motion fix", 0x76, False),  # F7
    ("Vegetation and Hair Fix", 0x77, False),  # F8
    ("soft edges", 0x75, False),  # F6
    # Switches DLSS Ray Reconstruction ON (NPC Motion's RayReconstructionKey; the user's ini sets F13 for tests only):
    # its "off" segments are Ray Reconstruction's. Not in the default run: --only 5.
    ("NPC Motion's Ray Reconstruction (switched on)", 0x7C, False),  # F13
    ("ray tracing's sun shadows", 0x2E, True),  # Delete: FF7RebirthRayTracing's SunShadowsKey (since 2026-11-15)
    ("ray tracing's AO", 0x2D, True),  # Insert: FF7RebirthRayTracing's RtAoKey (since 2026-11-20)
    # Switches the ray tracing's ambient light off (its GiKey, stage 5; ours at the start since its ini has GiOn=1):
    # its "off" segments are the game's ambient light, and the game's reflections too (ours need our ambient light's
    # rays). Not in the default run: --only 8.
    ("ray tracing's ambient light and reflections", 0x71, False),  # F2 (since 2026-11-21)
    # Switches the ray tracing's reflections off (its ReflectionsKey, stage 6, test sessions only: ours at the start
    # while its ambient light is on): its "off" segments are the game's. Not in the default run: --only 9.
    ("ray tracing's reflections", 0x80, False),  # F17 (since 2026-11-25)
]
DEFAULT_SWITCHES = (2, 3, 4, 6, 7)  # switch numbers of the default run: the installed mods' own switches

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
user32.GetForegroundWindow.restype = wintypes.HWND
user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
user32.IsWindowEnabled.argtypes = [wintypes.HWND]
user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
user32.MapVirtualKeyW.restype = wintypes.UINT
user32.GetAsyncKeyState.restype = ctypes.c_short
user32.GetWindowLongPtrW.argtypes = [wintypes.HWND, ctypes.c_int]
user32.GetWindowLongPtrW.restype = ctypes.c_ssize_t
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.QueryFullProcessImageNameW.argtypes = [
    wintypes.HANDLE,
    wintypes.DWORD,
    wintypes.LPWSTR,
    ctypes.POINTER(wintypes.DWORD),
]


def qpc():
    value = ctypes.c_int64()
    kernel32.QueryPerformanceCounter(ctypes.byref(value))
    return value.value


def qpc_frequency():
    value = ctypes.c_int64()
    kernel32.QueryPerformanceFrequency(ctypes.byref(value))
    return value.value


class _DisplayDevice(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("DeviceName", wintypes.WCHAR * 32), ("DeviceString", wintypes.WCHAR * 128),
                ("StateFlags", wintypes.DWORD), ("DeviceID", wintypes.WCHAR * 128), ("DeviceKey", wintypes.WCHAR * 128)]  # fmt: skip


NO_MONITOR = (
    "no monitor is on (switched off or unplugged): Windows keeps the desktop and the game renders at its usual pace, "
    "but no present completes, so PresentMon records nothing of any program and a screen recording gets no frame"
)


def monitor_on():
    """Whether a monitor hangs on one of the desktop's display outputs. With the monitor switched off Windows shows no
    present: PresentMon then writes no row and Desktop Duplication (ffmpeg's ddagrab) returns no frame, while the
    game and the add-on's own frame capturer go on as ever (2026-12-07, 12-08 and 12-09: taken for a fault that came
    and went; each time nobody was at the PC)."""
    index = 0
    while True:
        adapter = _DisplayDevice(cb=ctypes.sizeof(_DisplayDevice))
        if not user32.EnumDisplayDevicesW(None, index, ctypes.byref(adapter), 0):
            return False
        monitor = _DisplayDevice(cb=ctypes.sizeof(_DisplayDevice))
        if adapter.StateFlags & 1 and user32.EnumDisplayDevicesW(adapter.DeviceName, 0, ctypes.byref(monitor), 0):
            return True
        index += 1


def accepts_game_input(hwnd):
    # The engine's fatal-error dialog belongs to the game's own PID. Leave it and its disabled owner alone.
    name = ctypes.create_unicode_buffer(256)
    return bool(
        hwnd and user32.IsWindowEnabled(hwnd) and user32.GetClassNameW(hwnd, name, len(name)) and name.value != "#32770"
    )


def game_in_front():
    hwnd = user32.GetForegroundWindow()
    if not accepts_game_input(hwnd):
        return False
    pid = wintypes.DWORD()
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    handle = kernel32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return False
    try:
        buffer = ctypes.create_unicode_buffer(1024)
        size = wintypes.DWORD(1024)
        if not kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return False
        return os.path.basename(buffer.value).lower() == GAME
    finally:
        kernel32.CloseHandle(handle)


def game_windows():
    """The game's visible top-level windows with a title (its one game window)."""
    out = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {GAME}", "/NH", "/FO", "CSV"], capture_output=True, text=True
    ).stdout
    pids = {int(line.split('","')[1]) for line in out.splitlines() if line.lower().startswith(f'"{GAME}"')}
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value in pids and user32.IsWindowVisible(hwnd) and user32.GetWindowTextLengthW(hwnd) > 0:
            found.append(hwnd)
        return True

    user32.EnumWindows(each, 0)
    return found


def bring_game_to_front():
    """Restores the game's window if minimized and puts it in front (session 93: the Claude app took the front while
    a capture ran). True when the game is in front after."""
    found = game_windows()
    for hwnd in found:
        if not accepts_game_input(hwnd):
            continue
        if user32.IsIconic(hwnd):
            user32.ShowWindow(hwnd, 9)  # SW_RESTORE
        user32.SetForegroundWindow(hwnd)
    time.sleep(0.3)
    return game_in_front()


def game_running():
    result = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {GAME}", "/NH"], capture_output=True, text=True, check=True
    )
    if not result.stdout.strip():
        raise RuntimeError("Could not verify game status")
    return GAME in result.stdout.lower()


def modifiers_held():
    return any(user32.GetAsyncKeyState(vk) & 0x8000 for vk in (0x10, 0x11, 0x12, 0x5B, 0x5C))  # Shift Ctrl Alt Win


def wait_for_game(deadline, what):
    """Waits until the game is in front and no modifier is held, or `deadline` (time.time(), None: no end); prints
    when it had to wait more than a second, and for how long (a session's output then shows when something else had
    the foreground). False at the deadline."""
    start = time.time()
    said = False
    while not game_in_front() or modifiers_held():
        if not said and time.time() - start > 1.0:
            print(
                f"{time.strftime('%H:%M:%S')} waiting for the game to come in front (or a modifier key to be let go) "
                f"for {what}",
                flush=True,
            )
            said = True
        if deadline is not None and time.time() > deadline:
            return False
        time.sleep(0.25)
    if said:
        print(f"{time.strftime('%H:%M:%S')} the game in front again after {time.time() - start:.1f} s", flush=True)
    return True


def claude_overlay():
    """A visible topmost window of the Claude app (Claude.exe), described, or None. While the app's computer use holds
    the screen it puts topmost windows over everything ("Claude is using your computer", a floating panel, a frame
    round the screen), and then it takes any Esc, a script's too, as its Stop: on 2026-12-06 capture_run's Esc for the
    pause menu ended the Claude Code session three times that way, each time coming back with Remote Control off. The
    app's main window is not topmost (checked that day with no computer use on)."""
    found = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def each(hwnd, _):
        if not user32.IsWindowVisible(hwnd) or not user32.GetWindowLongPtrW(hwnd, -20) & 0x8:  # WS_EX_TOPMOST
            return True
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        handle = kernel32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
        if handle:
            try:
                buffer = ctypes.create_unicode_buffer(1024)
                size = wintypes.DWORD(1024)
                if (
                    kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size))
                    and os.path.basename(buffer.value).lower() == "claude.exe"
                ):
                    title = ctypes.create_unicode_buffer(256)
                    user32.GetWindowTextW(hwnd, title, 256)
                    found.append(f"window {hwnd} {title.value!r}")
            finally:
                kernel32.CloseHandle(handle)
        return True

    user32.EnumWindows(each, 0)
    return ", ".join(found) or None


def tap(vk, extended, wait_seconds):
    """Presses a key in the game, once it is in front and no modifier is held; False if that never happened.
    The game reads keys only from the system's input (posted WM_KEYDOWN messages do nothing, 2026-12-06), so Esc goes
    to the whole system too, and is refused while the Claude app shows a topmost window (claude_overlay)."""
    if vk == 0x1B:
        overlay = claude_overlay()
        if overlay:
            raise RuntimeError(
                f"Esc not sent: the Claude app has a topmost window ({overlay}), its computer use, which "
                "takes any Esc as its Stop"
            )
    if not wait_for_game(time.time() + wait_seconds, f"key {vk} (0x{vk:02X})"):
        return False
    scan = user32.MapVirtualKeyW(vk, 0)
    flags = 1 if extended else 0  # KEYEVENTF_EXTENDEDKEY
    user32.keybd_event(vk, scan, flags, 0)
    time.sleep(0.08)  # the add-ons read the key once per frame
    # The add-ons read keys with GetAsyncKeyState, which never sees some keys sent this way: 228 (0xE4) in session 89
    # switched nothing all session. A key that does not show as down here fails the run instead.
    seen = (user32.GetAsyncKeyState(vk) & 0x8000) != 0
    user32.keybd_event(vk, scan, flags | 2, 0)  # KEYEVENTF_KEYUP
    if not seen:
        raise RuntimeError(
            f"key {vk} (0x{vk:02X}) sent but never seen as down by GetAsyncKeyState: the add-ons cannot "
            "read it; choose another key"
        )
    return True


def main():  # noqa: C901
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out_dir")
    parser.add_argument("--segment", type=float, default=10.0, help="seconds per state (default 10)")
    parser.add_argument("--rounds", type=int, default=2, help="A/B/A rounds per switch (default 2)")
    parser.add_argument("--profile", type=float, default=15.0, help="seconds of CPU sampling at the end, 0 = none")
    parser.add_argument(
        "--profile-off",
        action="store_true",
        help="after the CPU sample with all on, another with the first tested switch off",
    )
    parser.add_argument(
        "--only",
        default="",
        help="comma-separated switch numbers to test (1-9; 1 = Shader Injector, "
        "no longer installed; 5 = NPC Motion's Ray Reconstruction; 6 = the "
        "ray tracing's sun shadows; 7 = its AO; 8 = its ambient light, "
        "switched on; 9 = its reflections, F17), default 2-4, 6 and 7",
    )
    parser.add_argument("--no-keys", action="store_true", help="press nothing: the same segments, all on")
    args = parser.parse_args()

    if not game_running():
        sys.exit(f"{GAME} is not running")
    if not os.path.exists(PRESENTMON):
        sys.exit(f"PresentMon not found: {PRESENTMON}")
    if not monitor_on():
        sys.exit(NO_MONITOR + ": nothing done (the ray tracing's log still has the frame time a window)")
    if args.profile > 0 and not os.path.exists(SAMPLER):
        sys.exit(f"{SAMPLER} missing: run .\\build.ps1 cpu_sampler")
    numbers = [int(i) for i in args.only.split(",")] if args.only else list(DEFAULT_SWITCHES)
    for i in numbers:
        if not 1 <= i <= len(SWITCHES) or SWITCHES[i - 1][1] is None:
            sys.exit(f"no switch {i} to test (1, Shader Injector, is no longer installed)")
    switches = [SWITCHES[i - 1] for i in numbers]
    os.makedirs(args.out_dir, exist_ok=True)
    total = args.segment * (1 + 2 * args.rounds * len(switches)) + args.profile + 15
    if not args.no_keys:
        print("Waiting for the game to be in front...", flush=True)
        while not game_in_front():
            time.sleep(0.25)
        print(f"Starting in 5 s; about {total / 60:.1f} minutes with hands off the controls.", flush=True)
        time.sleep(5.0)

    timeline = {"qpc_frequency": qpc_frequency(), "segment": args.segment, "segments": [], "events": []}
    gpu_log = open(os.path.join(args.out_dir, "gpu.csv"), "w")
    gpu_log.write("timestamp,memory_used_mib,gpu_util_pct,clock_mhz,power_w,temp_c,pstate,clock_event_reasons\n")
    gpu_log.flush()
    smi = subprocess.Popen(
        [
            "nvidia-smi",
            "--query-gpu=timestamp,memory.used,utilization.gpu,clocks.gr,power.draw,"
            "temperature.gpu,pstate,clocks_event_reasons.active",
            "--format=csv,noheader,nounits",
            "-lms",
            "1000",
        ],
        stdout=gpu_log,
        stderr=subprocess.DEVNULL,
    )
    pm = subprocess.Popen(
        [
            PRESENTMON,
            "--process_name",
            GAME,
            "--output_file",
            os.path.join(args.out_dir, "presentmon.csv"),
            "--qpc_time",
            "--no_console_stats",
            "--session_name",
            SESSION,
            "--stop_existing_session",
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    off = None  # the switch that is off right now
    try:
        # A ReShade screenshot (M6, Page Down) of the measured view; the 16-bit PNG takes about 2 s to save, so it
        # happens while PresentMon's trace session starts.
        if not args.no_keys and tap(0x22, True, 0):
            timeline["screenshot"] = qpc()
        time.sleep(4.0)

        def segment(label):
            start = qpc()
            print(f"  {label:32s}", end="", flush=True)
            time.sleep(args.segment)
            timeline["segments"].append({"label": label, "start": start, "end": qpc()})
            print(" done", flush=True)

        def press(index, state):
            name, vk, extended = switches[index]
            if args.no_keys:
                return
            if not tap(vk, extended, 0 if state == "off" else 600):
                raise RuntimeError(f"the game left the front; {name} not switched {state}")
            timeline["events"].append({"qpc": qpc(), "switch": name, "state": state})

        segment("all on")
        for _ in range(args.rounds):
            for i, (name, _, _) in enumerate(switches):
                press(i, "off")
                off = i
                segment("all on (no key)" if args.no_keys else f"{name} off")
                press(i, "on")
                off = None
                segment("all on")
    finally:
        if off is not None:
            name, vk, extended = switches[off]
            if tap(vk, extended, 600):
                timeline["events"].append({"qpc": qpc(), "switch": name, "state": "on"})
                print(f"{name} switched back on")
            else:
                print(f"WARNING: {name} is still OFF; press its key in the game")
        subprocess.run(
            [PRESENTMON, "--terminate_existing_session", "--session_name", SESSION],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        try:
            pm.wait(timeout=15)
        except subprocess.TimeoutExpired:
            pm.kill()
        smi.terminate()
        gpu_log.close()
        with open(os.path.join(args.out_dir, "timeline.json"), "w") as f:
            json.dump(timeline, f, indent=1)

    def sample(prefix):
        start = qpc()
        subprocess.run(
            [SAMPLER, GAME, str(args.profile), os.path.join(args.out_dir, prefix), "--hz", "250", "--threads", "16"],
            check=False,
        )
        return {"start": start, "seconds": args.profile}

    if args.profile > 0:
        print(f"Sampling the game's CPU threads for {args.profile:.0f} s...", flush=True)
        timeline["profile"] = sample("cpu")
        if args.profile_off and not args.no_keys:
            name, vk, extended = switches[0]
            if not tap(vk, extended, 0):
                print(f"The game is not in front: no CPU sample with {name} off.")
            else:
                try:
                    print(f"Sampling again with {name} off...", flush=True)
                    time.sleep(2.0)  # past the switch's first frames
                    timeline["profile_off"] = dict(sample("cpu_off"), switch=name)
                finally:
                    if tap(vk, extended, 600):
                        print(f"{name} switched back on")
                    else:
                        print(f"WARNING: {name} is still OFF; press its key in the game")
        with open(os.path.join(args.out_dir, "timeline.json"), "w") as f:
            json.dump(timeline, f, indent=1)
    # The GPU timer add-on's lines from this run, if it is installed (tools/native/gpu_timer.cpp).
    timer_csv = os.path.join(GAME_DIR, "FF7RebirthGpuTimer.csv")
    if os.path.exists(timer_csv) and timeline["segments"]:
        first, last = timeline["segments"][0]["start"], timeline["segments"][-1]["end"]
        with open(timer_csv) as src, open(os.path.join(args.out_dir, "gpu_timer.csv"), "w") as dst:
            for n, line in enumerate(src):
                if n == 0 or first <= int(line.split(",")[0]) <= last:
                    dst.write(line)
    print("Done; the game can be played again.", flush=True)
    # 2026-12-07 (session 104, past midnight): PresentMon saw no presents of any program, so it wrote no file, while
    # the game ran at its usual rate: the monitor was off (monitor_on, checked at the start since 2026-12-09; here for
    # one switched off during the run). Say so, not a traceback; the add-on's log ("The frame:" each window) still
    # times the frame.
    if not os.path.exists(os.path.join(args.out_dir, "presentmon.csv")):
        sys.exit(
            "PresentMon recorded no presents (none of any program: is the monitor on?); no report. The ray "
            "tracing's log still has the frame time a window (RayTracing/tools/session_summary.py)."
        )
    subprocess.run(
        [sys.executable, os.path.join(ROOT, "tools", "cpu_tools", "perf_report.py"), args.out_dir], check=False
    )


if __name__ == "__main__":
    main()
