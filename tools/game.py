"""The game started and closed for a test session: game.py start [--title] [--plain] [--save FILE] [--world-timeout S]
                                                                  [--settle S] [--launch-timeout S] [--load-row N]
                                                   game.py close [--force] [--put-back]
                                                   game.py status

start   refuses when the game already runs or another session's save backup is pending. Starts it through Steam,
        waits for the ray tracing's device line in ReShade.log, then from the title screen loads the newest save
        (Enter three times, four seconds apart: the title's prompt, Continue, its confirmation) and waits for the
        world. With --save it opens that save through Load Game, whose list is sorted by the time inside each save (its
        row comes from there; --load-row N opens another: 1 = newest, -1 = oldest). --title stops at the title screen. The request's
        time and the game's process go to build/game_session.json: close closes only a game this script started.
        Steam can take minutes over a launch (2026-12-09: an update of its shared redistributables ran an install
        script for two, two starts gave up after one and the game came up after both, with nobody to close it): while
        Steam's own log (logs/console_log.txt) shows a launch this script asked for under way, start waits for the
        process up to --launch-timeout (600 s) and says where Steam is; a game Steam starts after that is still this
        script's by that log (status says so, close closes it). A launch Steam holds for a person's answer (2026-12-11:
        its cloud sync failed 20 s into a launch, "waiting for user response to SynchronizingCloud "syncfailed"") is
        said once it has stood ten seconds (a launch that goes on passes such a line within its second: CreatingProcess
        "" on 2026-12-09), and while Steam holds it start asks for no other (Steam takes none: two requests came to nothing)
        and says so. Closing its "Launching..." window only hid it; a graceful restart of Steam (steam.exe -shutdown,
        then steam.exe -silent as its Run key has it, started outside the shell's process tree) let it go. A launch
        from before the running Steam began is gone. --settle S waits
        that long in the world before it returns: for half a minute after a load the game streams from the drive, and
        a full-size film begun then waits on its writer (2026-12-09: two presents of half a second, and the film
        cancelled itself with "the drive did not keep up"; the same drive idle wrote 1.5 GB a second). Use 45 before
        a film. --plain is for the game without our add-on (a control run: the add-on's file renamed away while the
        game is closed, to see what of a route's slow frames is the game's own): no line of the ray tracing's is
        there to wait for, so the device is ReShade's own line (3 s before ours) and the world is taken on the clock,
        12 s after the third Enter (with the add-on it came 4 s after it on 2026-12-09). With Capture=0 the
        device still has its line, but the world's lamps do not. Only the world uses the clock then.
close   asks the game's window to close (no key is sent) and waits for the process to end; --force ends it after 60 s.
        Then restores the original saves and removes the staged slot if unchanged. When the game
        has already ended it puts them back only with --put-back (the session's own game crashed; without it the
        user may have played since).
        Refuses a game this script did not start. Reports a fatal error from Unreal (Saved/Crashes) even if Windows
        has no Application Error event (crash_offset.py). Either returns code 3 when closed, because something
        of ours or the game's failed on the way out (2026-12-09: our add-on had aborted at every exit for days,
        unnoticed). With no game running and Steam still at a launch this script asked for, it says so and exits
        with 1: the game may yet come.
status  whether the game runs, whether this script started it, whether it is in front, and a launch of this script's
        that Steam has not finished.

No Esc is ever sent (the Claude app takes a system-wide Esc as its Stop). Exit code 0: done; 1: not done, said why;
3: fatal error on launch or a crash recorded at close. 4: closed by force after the 60 s timeout.
"""

import argparse
import ctypes
import glob
import os
import re
import subprocess
import sys
import time
import winreg
import xml.etree.ElementTree as ET
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_tools import crash_offset, hang_dump
from perf_session import GAME, GAME_DIR, bring_game_to_front, game_in_front, game_running, game_windows, tap
from session import journal, lifecycle, profile, replay, steam
from session.journal import SessionBusy
from session.lifecycle import CAPTURE_OFF_LINE as CAPTURE_OFF_LINE
from session.lifecycle import SESSION_OFF_LINE as SESSION_OFF_LINE
from session.lifecycle import STUCK_EXIT_LINE as STUCK_EXIT_LINE
from session.lifecycle import WORLD_LINE as WORLD_LINE
from session.lifecycle import title_inputs as title_inputs
from session.save_history import digest as digest
from session.steam import (
    ASKED_TO,
    LAUNCH_GRACE,
    held_for_answer,
    held_note,
    match_process,
    requested_launches,
    steam_note,
)
from session.steam import steam_launches as steam_launches

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
kernel32.OpenProcess.restype = wintypes.HANDLE
kernel32.GetProcessTimes.argtypes = [wintypes.HANDLE] + [ctypes.POINTER(wintypes.FILETIME)] * 4
kernel32.TerminateProcess.argtypes = [wintypes.HANDLE, wintypes.UINT]
kernel32.WaitForSingleObject.argtypes = [wintypes.HANDLE, wintypes.DWORD]
kernel32.WaitForSingleObject.restype = wintypes.DWORD
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
LOG = os.path.join(GAME_DIR, "ReShade.log")
MARKER = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "game_session.json")
STEAM_URL = "steam://rungameid/2909400"
WM_CLOSE = 0x0010
ES_CONTINUOUS, ES_SYSTEM_REQUIRED, ES_DISPLAY_REQUIRED = 0x80000000, 0x1, 0x2
MOUSEEVENTF_MOVE = 0x0001
# Treat all installed saves as the player's, including slot 27. Use --save to stage the cleared game
# for Chapter Selection in a free slot. A session writes saves (the game autosaves into
# slot 000), and the title's Continue loads the newest save of any slot, so start keeps a copy of every save file in
# SAVES_KEPT. After closing the game, restore originals and remove only the unchanged staged slot.
# New or replaced slots may have arrived from cloud sync. Leave them in the profile.
SAVE_FOLDERS = [
    os.path.join(os.path.expanduser("~"), docs, "My Games", "FINAL FANTASY VII REBIRTH", "Steam")
    for docs in (os.path.join("OneDrive", "Documents"), "Documents")
]
SAVES_KEPT = os.path.join(os.path.dirname(MARKER), "saves_kept")
# The output size and the window's mode, which the game keeps beside its saves' folder: kept and put back with them.
WINDOW_SETTINGS = os.path.join("Saved", "Config", "WindowsNoEditor", "GameUserSettings.ini")
# Where a slot's file holds the time it was saved, by which the game sorts its Load Game list.
SAVE_TIME = 0x3DC0


def now():
    return time.strftime("%H:%M:%S")


def process_ids(image):
    result = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {image}", "/NH", "/FO", "CSV"], capture_output=True, text=True, check=True
    )
    if not result.stdout.strip():
        raise RuntimeError(f"Could not verify process list for {image}")
    return sorted(
        int(line.split('","')[1])
        for line in result.stdout.splitlines()
        if line.lower().startswith(f'"{image.lower()}"')
    )


def game_pids():
    return process_ids(GAME)


def process_created(pid):
    """When the process began, seconds since 1970 (None when it cannot be asked)."""
    handle = kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return None
    try:
        return handle_created(handle)
    finally:
        kernel32.CloseHandle(handle)


def handle_created(handle):
    times = [wintypes.FILETIME() for _ in range(4)]
    done = kernel32.GetProcessTimes(handle, *[ctypes.byref(t) for t in times])
    if not done:
        return None
    return ((times[0].dwHighDateTime << 32) | times[0].dwLowDateTime) / 1e7 - 11644473600.0


def session_lock():
    # Decorators are created at import time. Resolve profile roots on entry.
    return journal.profile_lock(lambda: SAVE_FOLDERS, lambda: MARKER)


def read_marker():
    return journal.read_marker(MARKER)


def write_marker(marker):
    journal.publish_session(SAVE_FOLDERS, MARKER, marker)


def steam_log():
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
            root = winreg.QueryValueEx(key, "SteamPath")[0]
    except OSError:
        root = os.path.join(GAME_DIR, *[".."] * 6)  # the game in Steam's own library
    return os.path.normpath(os.path.join(root, "logs", "console_log.txt"))


def launches_asked(marker, *, ownership=False, strict=False):
    """Steam's launches of the game that this script asked for (the marker's requests), oldest first."""
    try:
        with open(steam_log(), "rb") as log:
            log.seek(0, os.SEEK_END)
            log.seek(max(0, log.tell() - 1_000_000))
            text = log.read().decode("utf-8", errors="replace")
    except OSError:
        if strict:
            raise
        return []
    if ownership:
        return steam.ownership_launches(text, marker.get("asked", []))
    return requested_launches(text, marker.get("asked", []), steam_started())


def steam_started():
    """When the running Steam began, seconds since 1970 (None when it does not run; the log's times are whole
    seconds, hence the second's grace where it is asked)."""
    pids = process_ids("steam.exe")
    times = [created for pid in pids if (created := process_created(pid)) is not None]
    if pids and not times:
        raise RuntimeError("Could not verify Steam's start time. Retry after checking Steam.")
    return min(times) if times else None


def under_way(marker):
    """The launch this script asked for that Steam has not finished (None when there is none)."""
    launches = [launch for launch in launches_asked(marker) if launch["task"] != "Completed"]
    return launches[-1] if launches else None


def coming(marker, when=None):
    """True while the game's process may yet come from a launch this script asked for: Steam has not finished the
    launch, or finished it less than LAUNCH_GRACE ago."""
    when = time.time() if when is None else when
    return still_coming(launches_asked(marker), when)


def still_coming(launches, when):
    return any(launch["task"] != "Completed" for launch in launches) or (
        bool(launches) and when - launches[-1]["moved"] < LAUNCH_GRACE
    )


def save_files():
    return profile.save_files(SAVE_FOLDERS, WINDOW_SETTINGS)


def replay_journal():
    return replay.ReplayJournal(read_marker, write_marker)


def keep_saves():
    if "saves" in read_marker():
        raise RuntimeError("Previous session still needs its backup")
    return profile.backup_saves(save_files(), SAVES_KEPT)


def bring_save(path):
    return replay_journal().stage_slot(path)


def save_time(path):
    """The time the game sorts a save by (100 ns since the year 1), 0 for a file that is no slot's."""
    with open(path, "rb") as save:
        save.seek(SAVE_TIME)
        ticks = save.read(8)
    return int.from_bytes(ticks, "little") if len(ticks) == 8 else 0


def row_of(slot):
    """Where the save `slot` stands in the game's Load Game list (title_inputs' row), None without a unique time.
    2026-12-26: two test saves newer than the player's own were opened as the oldest row, -1, and it was a save of
    the player's that opened, for a whole night's films."""
    times = {
        os.path.basename(path): save_time(path)
        for path in save_files()
        if re.fullmatch(r"ff7rebirth[0-9]{3}\.sav", os.path.basename(path), re.IGNORECASE)
    }
    if not times.get(slot) or list(times.values()).count(times[slot]) != 1:
        return None
    newer = sum(1 for when in times.values() if when > times[slot])
    older = sum(1 for when in times.values() if 0 < when < times[slot])
    return newer + 1 if newer <= older else -older - 1


def put_back_saves(kept, staged_slot=None):
    if kept:
        profile.restore(kept, staged_slot, folder=SAVES_KEPT, current=save_files(), game_running=game_running, now=now)


def session_process():
    """Return one (pid, creation time) for our test, or None if ambiguous.

    Match the marker by both fields as Windows reuses process IDs. During
    startup, wait for Steam to report the PID for this request.
    """
    return match_process(read_marker(), game_pids(), process_created, lambda m: launches_asked(m, ownership=True))


def ours():
    return session_process() is not None


def record_process(process):
    """Bind the verified instance only if it is still the sole running game."""
    if process is None or game_pids() != [process[0]] or process_created(process[0]) != process[1]:
        return False
    marker = read_marker()
    marker["games"] = [list(process)]
    marker["started"] = time.strftime("%Y-%m-%d %H:%M:%S")
    write_marker(marker)
    return True


def claim():
    # Steam can report the final game process a few seconds after the launcher.
    for _ in range(12):
        if record_process(session_process()):
            return True
        time.sleep(0.5)
    print("Steam did not identify a single game for this request. Left it alone.")
    return False


def log_since(started):
    """ReShade.log's text if the game wrote it after `started` (ReShade starts the file afresh at each launch)."""
    try:
        if os.path.getmtime(LOG) < started:
            return ""
        return open(LOG, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


def engine_crash(process):
    """Unreal can handle a fatal error itself, with a dialog but no Windows Application Error event.
    Match its report to this run by executable, PID and process lifetime. Never print the report's personal fields.
    """
    pid, created = process
    for saves in SAVE_FOLDERS:
        pattern = os.path.join(
            glob.escape(os.path.dirname(saves)), "Saved", "Crashes", "UE4CC-*", "CrashContext.runtime-xml"
        )
        for path in glob.iglob(pattern):
            try:
                if os.path.getmtime(path) < created:
                    continue
                props = ET.parse(path).find("RuntimeProperties")
            except (OSError, ET.ParseError, LookupError, ValueError):
                continue  # Unreal can still be writing this, try again at close
            if props is None or props.findtext("ProcessId") != str(pid):
                continue
            if props.findtext("ExecutableName", "").lower() != os.path.splitext(GAME)[0]:
                continue
            kind = props.findtext("CrashType")
            if kind not in ("Crash", "Assert", "GPUCrash", "OutOfMemory", "Hang"):
                continue
            frame = re.search(r"^\s*([\w.-]+)\s+0x[\da-f]+\s*\+\s*([\da-f]+)", props.findtext("PCallStack", ""), re.I)
            return f"{kind} in {frame[1]} + {frame[2]}" if frame else kind
    return None


def session_crashed():
    marker = read_marker()
    for process in marker.get("games", marker.get("last_games", [])):
        crash = engine_crash(process)
        if crash:
            print(f"{now()} Unreal recorded a fatal error for the test process {process[0]}: {crash}", flush=True)
            return True
    return False


def wait_for_process(started, timeout):
    """True once the game's process is there: within a minute, or within `timeout` while Steam's log shows the launch
    this script asked for under way or just finished (where Steam is gets a line once it has stood there for ten
    seconds)."""
    said = ""
    while not game_running():
        waited = time.time() - started
        marker = read_marker()
        launch = under_way(marker)
        if held_for_answer(launch):
            print(f"{now()} the game is not running: {held_note(launch)}", flush=True)
            return False
        if launch and launch["task"] != said and time.time() - launch["moved"] >= 10.0:
            said = launch["task"]
            since = time.strftime("%H:%M:%S", time.localtime(launch["moved"]))
            print(f"{now()} Steam is at {said} (since {since})", flush=True)
        if waited > timeout or (waited > 60.0 and not coming(marker)):
            print(f"{now()} the game is not running" + (steam_note(launch) if launch else ""), flush=True)
            return False
        time.sleep(1.0)
    return True


def wait_for(started, found, timeout, what):
    """True once ReShade.log (written since `started`) has what `found` looks for; the game's process is there when
    this is called, so a game no longer running has ended."""
    end = time.time() + timeout
    while time.time() < end:
        if found(log_since(started)):
            print(f"{now()} {what}", flush=True)
            return True
        if not game_running():
            print(f"{now()} the game is not running", flush=True)
            return False
        time.sleep(1.0)
    print(f"{now()} not within {timeout:.0f} s: {what}", flush=True)
    return False


def wake_screen():
    """Wakes the screen and keeps it on while this script runs. Off, it gives no picture of itself and a session's
    first capture key did not reach the game (2026-12-24)."""
    kernel32.SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED)
    for step in (1, -1):
        user32.mouse_event(MOUSEEVENTF_MOVE, step, 0, 0, 0)
        time.sleep(0.05)


def stage_device_profile(path):
    fingerprint = profile.stage_device_profile(
        path, read_marker().get("saves", {}), SAVES_KEPT, game_running=game_running, save_files=save_files
    )
    print(f"{now()} temporary graphics profile {fingerprint}", flush=True)


def prepare_replay(args, previous):
    """Back up the profile and resolve a requested slot before any launch request."""
    saves = keep_saves()
    # A failed slot copy must be recoverable without attributing a launch to Steam.
    transaction = replay_journal()
    transaction.reserve(saves)
    args.reused_slot = None
    if args.save:
        # Staging a byte-for-byte copy of a manual save creates a tie in Load Game.
        # Keep the original in the backup set and never mark it as a temporary slot.
        slot = None
        if saves and args.load_row is None and not args.title:
            wanted = digest(args.save)
            for path, fingerprint in saves.items():
                name = os.path.basename(path)
                if fingerprint == wanted and re.fullmatch(r"ff7rebirth(?!000)[0-9]{3}\.sav", name, re.I):
                    slot = name
                    args.reused_slot = path
                    break
        if slot is None:
            slot = bring_save(args.save)
        if slot is None:
            if saves:
                transaction.cancel(previous)
            print(f"{args.save}: no save folder or no free slot: nothing started")
            return None
        if args.load_row is None and not args.title:
            args.load_row = row_of(slot)
            if args.load_row is None:
                # No game was launched. Leave any concurrent profile changes alone.
                transaction.cancel(previous)
                print(f"{slot}: missing or ambiguous save timestamp. Nothing started.")
                return None
        action = "using existing" if args.reused_slot else "staged as"
        print(f"{now()} {os.path.basename(args.save)} {action} {slot}, row {args.load_row}", flush=True)
    return saves


def dispatch_replay(args, saves):
    """Only a successful Steam dispatch can confer ownership of a later process."""
    if getattr(args, "device_profile", None):
        stage_device_profile(args.device_profile)
    wake_screen()
    if game_running():
        raise RuntimeError("Game started during staging. Left it alone and retained recovery data.")
    if args.reused_slot:
        path = args.reused_slot
        if digest(path) != saves[path] or row_of(os.path.basename(path)) != args.load_row:
            raise RuntimeError("Manual save or load order changed before launch. Recovery data retained.")
    staged = bool(args.save) and not args.reused_slot
    return replay_journal().dispatch(saves, staged, lambda: os.startfile(STEAM_URL))


@session_lock()
def start(args):
    if game_running():
        print(
            f"the game already runs ({'started by this script' if ours() else 'not started by this script'}): "
            "nothing started"
        )
        return 1
    previous = read_marker()
    held = under_way(previous)
    if held_for_answer(held):
        print(f"{held_note(held)}: nothing started")
        return 1
    if launch_pending(previous):
        print("Steam can still start the previous session. Nothing started.")
        return 1
    if "saves" in previous:
        print(f"previous session's saves pending in {SAVES_KEPT}: nothing started")
        return 1
    saves = prepare_replay(args, previous)
    if saves is None:
        return 1
    started = dispatch_replay(args, saves)
    print(f"{now()} started through Steam", flush=True)
    launch = lifecycle.Launch(
        now=now,
        game_running=game_running,
        session_crashed=session_crashed,
        log_since=log_since,
        wait_for_process=wait_for_process,
        claim=claim,
        owns_process=ours,
        wait_for=wait_for,
        bring_game_to_front=bring_game_to_front,
        tap=tap,
        game_in_front=game_in_front,
    )
    return lifecycle.enter_world(launch, args, started)


def exit_crash(asked):
    """3 and a line when Windows recorded the game's exit as a crash since `asked` (its event may take a few seconds
    to appear after the process is gone), else 0."""
    for _ in range(3):
        found = crash_offset.events(time.time() - asked + 5.0)
        if found:
            namer = crash_offset.Namer(crash_offset.BUILD)
            print(f"{now()} THE EXIT WAS RECORDED AS A CRASH: {crash_offset.describe(found[0], namer)}")
            return 3
        time.sleep(2.0)
    return 0


def launch_pending(marker):
    if "dispatching" in marker:
        marker = {"asked": [marker["dispatching"]]}
    # Steam may still be starting up before the first line appears in its log.
    asked = marker.get("asked", [])
    if not asked:
        return False
    # A new action between two log reads must never be mistaken for a finished launch.
    try:
        launches = launches_asked(marker, strict=True)
    except OSError:
        print("Cannot read Steam's launch log. Keeping the recovery marker until the log is available.")
        return True
    now = time.time()
    if still_coming(launches, now):
        return True
    return (
        not marker.get("games")
        and now - asked[-1] <= ASKED_TO
        and not any(steam.matches_request(launch, asked[-1]) for launch in launches)
    )


@session_lock()
def settle_saves():
    """The save files put back once this script has closed its game; the marker then forgets them."""
    marker = read_marker()
    if launch_pending(marker) or game_running():
        print("Game running or Steam launch pending. Preserved the recovery marker and backup. Retry close later.")
        return False
    return replay_journal().restore(marker, put_back_saves, save_files)


def write_dump(pid):
    try:
        return hang_dump.write(pid)
    except OSError as error:
        return f"none, {error}"


def force_close(process):
    # The user might have relaunched during the minute spent waiting for a
    # graceful exit. A process name or a recycled PID alone cannot identify it.
    if process is None or session_process() != process:
        print(f"{now()} the test process changed during close. Left the game and saves alone.")
        return 1
    # Keep the same kernel object through dump collection, even if Windows reuses the PID.
    access = 0x1000 | 0x0001 | 0x100000  # QUERY_LIMITED_INFORMATION, TERMINATE, SYNCHRONIZE
    handle = kernel32.OpenProcess(access, False, process[0])
    if not handle:
        print(f"{now()} cannot open the test process for shutdown")
        return 1
    try:
        if handle_created(handle) != process[1]:
            print(f"{now()} process changed before shutdown")
            return 1
        print(f"{now()} its threads (tools/cpu_tools/hang_dump.py read): {write_dump(process[0])}")
        if kernel32.WaitForSingleObject(handle, 0) == 258:  # WAIT_TIMEOUT, still running
            kernel32.TerminateProcess(handle, 1)
        if kernel32.WaitForSingleObject(handle, 3000) != 0:
            print(f"{now()} cannot confirm the test process exited")
            return 1
    finally:
        kernel32.CloseHandle(handle)
    running = game_running()
    print(
        f"{now()} the game did not close in 60 s. Finished timeout recovery for PID {process[0]}. Running now {running}"
    )
    if running:
        return 1
    if not settle_saves():
        return 1
    return 4  # the run failed even when recovery succeeded


@session_lock()
def close(args):
    if not game_running():
        launch = under_way(read_marker())
        print("the game is not running" + (steam_note(launch) if launch else ""))
        if "saves" in read_marker():
            if args.put_back:  # the session's game ended by itself (a crash) and no one played since
                if launch or not settle_saves():
                    return 1
                if session_crashed():
                    return 3
            else:
                print(
                    f"  (not put back, the user may have played since: the session's copy of the saves in "
                    f"{SAVES_KEPT}; --put-back when the session's own game crashed)"
                )
        return 1 if launch else 0
    process = session_process()
    if process is None:
        print("Could not identify a single game started by this script. Left the game alone.")
        return 1
    asked = time.time()
    for hwnd in game_windows():
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(wintypes.HWND(hwnd), ctypes.byref(owner))
        if owner.value != process[0] or process_created(owner.value) != process[1]:
            continue
        user32.PostMessageW(wintypes.HWND(hwnd), WM_CLOSE, 0, 0)
    shutdown = lifecycle.Shutdown(
        now=now,
        game_running=game_running,
        session_crashed=session_crashed,
        log_since=log_since,
        settle_saves=settle_saves,
        exit_crash=exit_crash,
        write_dump=write_dump,
        force_close=force_close,
    )
    return lifecycle.await_exit(shutdown, process, asked, getattr(args, "force", False))


def status(_args):
    launch = under_way(read_marker())
    print(
        f"running {game_running()} (pids {game_pids()}), started by this script {ours()}, in front {game_in_front()}"
        + (steam_note(launch) if launch else "")
    )
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    start_parser = commands.add_parser("start")
    start_parser.add_argument("--title", action="store_true", help="stop at the title screen")
    start_parser.add_argument("--save", help="load a matching manual save or stage a test save in a free slot")
    start_parser.add_argument("--load-row", type=int, help="Load Game list position (1 newest, -1 oldest), not slot ID")
    start_parser.add_argument("--plain", action="store_true", help="the game without our add-on: no line of ours")
    start_parser.add_argument("--world-timeout", type=float, default=240.0)
    start_parser.add_argument("--settle", type=float, default=0.0, help="seconds in the world before returning")
    start_parser.add_argument("--launch-timeout", type=float, default=600.0, help="for Steam to start the game")
    close_parser = commands.add_parser("close")
    close_parser.add_argument("--force", action="store_true")
    close_parser.add_argument("--put-back", action="store_true", help="the saves too when the game already ended")
    commands.add_parser("status")
    args = parser.parse_args()
    if args.command == "start" and args.load_row is not None and (args.title or not 1 <= abs(args.load_row) <= 100):
        parser.error("--load-row needs a nonzero row in -100..100 and cannot be combined with --title")
    try:
        sys.exit({"start": start, "close": close, "status": status}[args.command](args))
    except SessionBusy as error:
        sys.exit(str(error))


if __name__ == "__main__":
    main()
