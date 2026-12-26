"""A scripted run-around in the game, measured: route_session.py OUT_DIR --route STEPS [--film NAME] [--label NAME]
                                              route_session.py --look PNG [--keys VK,VK,...] [--gap S] [--settle S]

For what only shows while moving (frame-time spikes, lighting that pops in, our scene falling out of the view's fit;
the play session of 2026-12-08). Start it with the game running and loaded in; it brings the game in front once, then
plays STEPS, comma-separated, each one of
  KEYS:SECONDS[@DX[;DY]]  hold the letter keys (W A S D ..., `^` first: with Shift) for SECONDS while moving the mouse
                          DX, DY pixels every 1/100 s (the camera): W:6  ^W:8  WD:3  W:6@3  :2@8 (a turn alone);
                          +VK/AT after it, any number of times: key VK pressed AT seconds into the hold, the keys
                          staying down (W:2.6+230/1.8: a debug view switched on in mid-run)
  wait:SECONDS            nothing
  tap:VK                  one key press (0x.. or decimal; never Esc)
while PresentMon records every frame (OUT_DIR/presentmon.csv). Every held key is let go at the end, whatever happens.
It then writes OUT_DIR/route.json (each step's local start and end as ReShade.log writes time, and the performance
counter's), copies the log's lines of the run into OUT_DIR/reshade.log, and prints:
  - the frames: count, mean and median frame time, 99th and 99.9th percentile, the slowest, and the spikes (a frame
    later than 1.6x the median of the 31 before it and 3 ms more: the rule of FF7RebirthRayTracing's frame_spikes.hpp)
    with their time over those medians, for the route and per step;
  - from the ray tracing's log lines of the run: how often our scene fit the view, each stop and start, the draw
    lists that came late, and its own "Frame spikes" lines (what the add-on did in the worst frames).
--film NAME also films the route with the ray tracing's own frame capturer (its CaptureKey, 220, and a
CaptureSequence this script writes into the installed ini: every --every-th present, 1/--scale size, into the ini's
DumpFolder as NAME.raw; RayTracing/tools/film.py looks through it; --toggles gives the capture step toggles to hold
for the route, such as enabled=0 for the game's own lighting; --crop X0,Y0,X1,Y1 films that box of the picture
alone, which at full size (--scale 1 --every 1) is what keeps the drive and the game's pace: a whole 4K picture is
33 MB a frame). A filmed run is not a clean timing run: the capturer copies the picture off the GPU. The film gets
no more frames than leave 24 GB free on its drive, and none is started without room for the route. (The screen
itself cannot be recorded reliably while the game owns it: Windows' Desktop Duplication gave ffmpeg no frame on
2026-12-08.)
--analyse-only prints the numbers again from OUT_DIR. --look: optional key presses (--gap seconds apart), --settle
seconds, then one frame of the game through the capturer as a PNG a quarter the size, to see where the party stands.
The game takes keys only while in front: a step during which it was not is named, and the exit code is 2.
"""

import argparse
import csv
import ctypes
import itertools
import json
import os
import re
import shutil
import statistics
import subprocess
import sys
import time

import shared_python  # noqa: F401

# isort: split
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "RayTracing", "tools"))
import frame_spikes
import installed_ini
from frame_capture import decode_frame_to_scrgb, to_sdr
from orbit_session import clock, key
from perf_session import (
    GAME,
    GAME_DIR,
    NO_MONITOR,
    PRESENTMON,
    bring_game_to_front,
    game_in_front,
    game_running,
    monitor_on,
    tap,
)

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
MOUSEEVENTF_MOVE = 0x0001
STEP_SECONDS = 0.01
KEY_APART = 0.2  # seconds between two presses of one key (a press is held 0.08 s; the add-ons read keys once a frame)
SESSION = "FF7RebirthModsRoute"
LOG = os.path.join(GAME_DIR, "ReShade.log")
CAPTURE_KEY = 220
SPIKE_RECENT, SPIKE_FACTOR, SPIKE_FLOOR_MS = 31, 1.6, 3.0
# Slow frames in absolute terms: over the route's (or step's) median by the first number of ms or more, counted at
# the others too. The spike rule above scales with the frame time, so it cannot compare a run at 8 ms a frame with one
# at 18; these can (a control without the add-on against a run with it).
OVER_MS = (6.0, 10.0, 15.0, 20.0)
VK_SHIFT = 0xA0  # the left one


def qpc():
    """The performance counter's ticks, as PresentMon's --qpc_time writes them."""
    value = ctypes.c_int64()
    kernel32.QueryPerformanceCounter(ctypes.byref(value))
    return value.value


def qpc_frequency():
    value = ctypes.c_int64()
    kernel32.QueryPerformanceFrequency(ctypes.byref(value))
    return value.value


def ini_value(name):
    return installed_ini.value(installed_ini.RAY_TRACING, name)


def set_ini(name, value):
    installed_ini.set_value(installed_ini.RAY_TRACING, name, value)


def wait_log(offset, needles, timeout):
    """The first line of ReShade.log after byte `offset` holding one of `needles`, or None after `timeout` seconds."""
    end = time.time() + timeout
    while time.time() < end:
        with open(LOG, "rb") as f:
            f.seek(offset)
            for line in f.read().decode("utf-8", errors="replace").splitlines():
                if any(n in line for n in needles):
                    return line
        time.sleep(0.25)
    return None


FILM_KEEP_FREE = 24 << 30  # bytes a film leaves free on its drive
FILM_ENDED = ("Frame capture cancelled", "Frame capture step written", "Capture done")


def film_frames(seconds, every, scale, crop, folder):
    """How many frames a film of `seconds` may take: no more than the route can have (240 presents a second), and no
    more than leave FILM_KEEP_FREE on the drive; with them the bytes of one frame (4 a pixel)."""
    width, height = user32.GetSystemMetrics(0), user32.GetSystemMetrics(1)
    if crop:
        x0, y0, x1, y1 = crop
        width, height = (x1 or width) - x0, (y1 or height) - y0
    frame_bytes = max(width // scale, 1) * max(height // scale, 1) * 4
    room = max(shutil.disk_usage(folder).free - FILM_KEEP_FREE, 0) // frame_bytes
    return min(100000, int(seconds * 240 / every), room), frame_bytes


def end_film(offset):
    """Ends the film started at the log's byte `offset` with the capture key, and returns the capturer's last word.
    A film that already ended by itself (the drive did not keep up, its frames ran out) gets no key: the key would
    start another. The key is pressed again only while the log shows it was not seen."""
    done = wait_log(offset, FILM_ENDED, 0.3)
    for _ in range(5):
        if done:
            break
        at = os.path.getsize(LOG)
        tap(CAPTURE_KEY, False, 20)
        done = wait_log(at, FILM_ENDED, 3)
    if done and "Frame capture cancelled" in done:
        written = wait_log(offset, ("Frame capture step written", "Capture done"), 30)
        if written:
            done = f"{done.split(' | ')[-1]}; {written.split(' | ')[-1]}"
    return done.split(" | ")[-1] if done else "no line from the capturer: THE FILM MAY STILL RUN"


def start_capture(sequence, timeout=20):
    """Starts the frame capturer on `sequence`; the log line that says so (None: it did not start). The ini has it only
    until the add-on has read it: a session that holds this route finds its own settings again at its end."""
    usual = ini_value("CaptureSequence")
    set_ini("CaptureSequence", sequence)
    try:
        offset = os.path.getsize(LOG)
        if not tap(CAPTURE_KEY, False, timeout):
            return None
        line = wait_log(
            offset, ("Frame capture started", "Frame capture rejected", "Frame capture sequence rejected"), timeout
        )
        return line if line and "started" in line else None
    finally:
        set_ini("CaptureSequence", usual)


def parse_route(spec):
    steps = []
    for item in spec.split(","):
        item = item.strip()
        if not item:
            continue
        head, _, rest = item.partition(":")
        if head == "wait":
            steps.append({"step": item, "kind": "wait", "seconds": float(rest)})
        elif head == "tap":
            vk = int(rest, 0)
            if vk == 0x1B:
                raise ValueError("no Esc in a route (the Claude app takes it as its Stop)")
            steps.append({"step": item, "kind": "tap", "vk": vk})
        else:
            rest, *presses = rest.split("+")
            timing, _, mouse = rest.partition("@")
            dx, _, dy = mouse.partition(";")
            shift = head.startswith("^")
            keys = head.lstrip("^").upper()
            if not all("A" <= k <= "Z" for k in keys):
                raise ValueError(f"step {item!r}: keys are letters")
            taps = []
            for press in presses:
                vk, _, at = press.partition("/")
                if int(vk, 0) == 0x1B:
                    raise ValueError("no Esc in a route (the Claude app takes it as its Stop)")
                taps.append((float(at), int(vk, 0)))
            taps.sort()
            for (at, vk), (later, other) in itertools.pairwise(taps):
                if vk == other and later - at < KEY_APART - 1e-6:
                    raise ValueError(
                        f"step {item!r}: key {vk} pressed twice within {KEY_APART} s (the add-ons read a key once a "
                        "frame, so the second press can read as the first held on: e_old_a, 2026-12-09)"
                    )
            steps.append(
                {
                    "step": item,
                    "kind": "hold",
                    "keys": keys,
                    "shift": shift,
                    "seconds": float(timing),
                    "dx": float(dx or 0),
                    "dy": float(dy or 0),
                    "taps": taps,
                }
            )
    if not steps:
        raise ValueError("an empty route")
    return steps


def play(step, behind):
    """One step; adds to `behind` the seconds the game was not in front during it."""
    if step["kind"] == "wait":
        end = time.perf_counter() + step["seconds"]
        while time.perf_counter() < end:
            if not game_in_front():
                behind[0] += 0.1
            time.sleep(0.1)
        return
    if step["kind"] == "tap":
        if not tap(step["vk"], False, 10):
            behind[0] += 10
        time.sleep(KEY_APART)  # a next tap of the same key must find it let go for a few frames
        return
    held = []
    try:
        if step["shift"]:
            user32.keybd_event(VK_SHIFT, user32.MapVirtualKeyW(VK_SHIFT, 0), 0, 0)
            held.append(None)
        for k in step["keys"]:
            key(ord(k), True)
            held.append(ord(k))
        start = time.perf_counter()
        end = start + step["seconds"]
        next_step = start
        carry_x = carry_y = 0.0
        taps = list(step.get("taps", []))
        while time.perf_counter() < end:
            if taps and time.perf_counter() - start >= taps[0][0]:
                if not tap(taps.pop(0)[1], False, 1):
                    behind[0] += 1
                next_step = time.perf_counter()
            if game_in_front():
                carry_x += step["dx"]
                carry_y += step["dy"]
                mx, my = int(carry_x), int(carry_y)
                if mx or my:
                    user32.mouse_event(MOUSEEVENTF_MOVE, mx, my, 0, 0)
                    carry_x -= mx
                    carry_y -= my
            else:
                behind[0] += STEP_SECONDS
            next_step += STEP_SECONDS
            time.sleep(max(0.0, next_step - time.perf_counter()))
    finally:
        for vk in reversed(held):
            if vk is None:
                user32.keybd_event(VK_SHIFT, user32.MapVirtualKeyW(VK_SHIFT, 0), 2, 0)
            else:
                key(vk, False)


def load_frames(path):
    """The game's frames on its busiest swap chain: (performance counter ticks at its CPU start, frame ms, GPU busy
    ms, CPU busy ms)."""
    rows = {}
    with open(path, newline="", encoding="utf-8-sig") as f:
        for r in csv.DictReader(f):
            rows.setdefault(r["SwapChainAddress"], []).append(r)
    if not rows:
        return []
    frames = []
    for r in max(rows.values(), key=len):
        try:
            ft = float(r["MsBetweenPresents"])
            t = int(r["CPUStartQPC"])
        except ValueError:
            continue

        def num(name, r=r):
            try:
                return float(r[name])
            except (KeyError, ValueError):
                return float("nan")

        frames.append((t, ft, num("MsGPUBusy"), num("MsCPUBusy")))
    frames.sort()
    return frames


def spikes_of(frames):
    """Indices of the frames later than SPIKE_FACTOR times the median of the SPIKE_RECENT before them and SPIKE_FLOOR_MS
    more, each with that median."""
    found = []
    for i in range(SPIKE_RECENT, len(frames)):
        median = statistics.median(f[1] for f in frames[i - SPIKE_RECENT : i])
        if frames[i][1] > SPIKE_FACTOR * median and frames[i][1] - median >= SPIKE_FLOOR_MS:
            found.append((i, median))
    return found


def start_presentmon(csv_path):
    """PresentMon recording the game's presents into `csv_path` (any file there from a start given up is removed).

    2026-12-08 and 2026-12-09: now and then a start records nothing at all while the next one does, so the route
    checks the file three seconds on (the game presents all the time, and PresentMon writes as it goes). With no
    monitor on it never records anything (perf_session.monitor_on): the route says so and starts it once."""
    if os.path.exists(csv_path):
        os.remove(csv_path)
    return subprocess.Popen(
        [
            PRESENTMON,
            "--process_name",
            GAME,
            "--output_file",
            csv_path,
            "--qpc_time",
            "--no_console_stats",
            "--session_name",
            SESSION,
            "--stop_existing_session",
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )


def stop_presentmon(pm):
    subprocess.run(
        [PRESENTMON, "--terminate_existing_session", "--session_name", SESSION],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        pm.wait(timeout=15)
    except subprocess.TimeoutExpired:
        pm.kill()


def describe(frames, name, start, frequency):
    """The frames' numbers; a spike's time is in seconds after `start` (ticks)."""
    if len(frames) < SPIKE_RECENT + 2:
        print(f"  {name}: {len(frames)} frames (too few)")
        return
    ft = sorted(f[1] for f in frames)
    seconds = sum(ft) / 1000.0
    over = [t - statistics.median(ft) for t in ft if t - statistics.median(ft) >= OVER_MS[0]]
    found = spikes_of(frames)
    excess = sum(frames[i][1] - median for i, median in found)
    worst = sorted(found, key=lambda s: frames[s[0]][1] - s[1], reverse=True)[:4]
    print(
        f"  {name}: {len(ft)} frames in {seconds:.1f} s, mean {sum(ft) / len(ft):.2f} ms, median "
        f"{statistics.median(ft):.2f}, p99 {ft[int(0.99 * (len(ft) - 1))]:.1f}, p99.9 "
        f"{ft[int(0.999 * (len(ft) - 1))]:.1f}, slowest {ft[-1]:.1f}; spikes {len(found)} "
        f"({60.0 * len(found) / seconds:.1f} a minute), {excess:.0f} ms over their medians; over the median by "
        f"{OVER_MS[0]:.0f} ms or more {len(over)} frames, {sum(over):.0f} ms in all ("
        + ", ".join(f"by {limit:.0f}: {sum(o >= limit for o in over)}" for limit in OVER_MS[1:])
        + ")"
        + (
            "; the worst "
            + ", ".join(
                f"{frames[i][1]:.1f} ms at {(frames[i][0] - start) / frequency:.1f} s (GPU "
                f"busy {frames[i][2]:.1f}, CPU busy {frames[i][3]:.1f})"
                for i, _ in worst
            )
            if worst
            else ""
        )
    )


def analyse(out_dir):
    route = json.load(open(os.path.join(out_dir, "route.json")))
    csv_path = os.path.join(out_dir, "presentmon.csv")
    if not os.path.exists(csv_path):  # no monitor on (2026-12-08: taken for a Windows update's doing), or a bad start
        print("PresentMon wrote no frames: no frame times (the ray tracing's own Frame spikes lines below stand).")
    frames = load_frames(csv_path) if os.path.exists(csv_path) else []
    frequency = route["qpc_frequency"]
    first = route["steps"][0]["qpc"][0]
    print(f"Frames (PresentMon; times in seconds after the route's start, {route['steps'][0]['start']}):")
    describe([f for f in frames if first <= f[0] < route["steps"][-1]["qpc"][1]], "the route", first, frequency)
    for s in route["steps"]:
        describe([f for f in frames if s["qpc"][0] <= f[0] < s["qpc"][1]], f"step {s['step']}", first, frequency)
    log = os.path.join(out_dir, "reshade.log")
    if not os.path.exists(log):
        return
    fit = unfit = late = lists_at_light = checks = presents = spike_count = 0
    slowest = 0.0
    lines = open(log, encoding="utf-8", errors="replace").read().splitlines()
    print("The ray tracing's log during the run:")
    for line in lines:
        text = line.split(" | ")[-1]
        text = text.split("Ray Tracing: ", 1)[-1]
        stamp = line[:12]
        judged = re.search(r"judged to fit (\d+) times this window, not to (\d+)", text)
        batches = re.search(r"lists processed in themselves (\d+)", text)
        at_light = re.search(r"staged and batched there (\d+)", text)
        if "fitting the view" in text or "Unfit snapshot" in text:
            print(f"  {stamp} {text}")
        elif "Check picture" in text:
            checks += 1
        elif judged:
            fit += int(judged.group(1))
            unfit += int(judged.group(2))
        elif text.startswith("Frame spikes:"):
            spikes = frame_spikes.window(text)
            if spikes:
                spike_count += int(spikes["late"])
                presents += int(spikes["presents"])
                slowest = max(slowest, spikes["slowest"])
            for spike in re.findall(r"A spike of [^A]*?staged \d+ \([\d.]+ MB\)\.", text):
                print(f"  {stamp} {spike[:400]}")
        elif text.startswith("Guard:") or text.startswith("Late list"):
            print(f"  {stamp} {text[:300]}")
        if batches:
            late += int(batches.group(1))
        if at_light:
            lists_at_light += int(at_light.group(1))
    print(
        f"  Frames judged: our scene fit {fit}, did not {unfit}; draw lists processed late {late}, lists whose own "
        f"draws were batched at their light draw {lists_at_light}; depth check pictures {checks}."
    )
    print(
        f"  Presents the add-on saw in its windows: {presents}, {spike_count} of them spikes (1.6x the median of the "
        f"31 before and 3 ms more), the slowest {slowest:.1f} ms."
    )


def look(args):
    if not bring_game_to_front():
        print("the game did not come in front", flush=True)
    for vk in [int(v, 0) for v in args.keys.split(",") if v]:
        if vk == 0x1B:
            sys.exit("no Esc here")
        print(f"{clock()} key 0x{vk:02X}: {tap(vk, False, 30)}", flush=True)
        time.sleep(args.gap)
    time.sleep(args.settle)
    folder = ini_value("DumpFolder")
    if not folder:
        sys.exit("the installed ini has no DumpFolder: the capturer has nowhere to write")
    offset = os.path.getsize(LOG)
    if not start_capture("look:1:2:scale=2"):
        sys.exit("the capturer did not start (CaptureKey=220 in the installed ini? the game in front?)")
    if not wait_log(offset, ("Capture done",), 30):
        sys.exit("the capture did not finish")
    meta = json.load(open(os.path.join(folder, "look.json"), encoding="utf-8"))
    raw = open(os.path.join(folder, "look.raw"), "rb").read()
    rgb = decode_frame_to_scrgb(raw, meta["width"], meta["height"], meta["dxgi_format"], meta.get("color_space", ""))
    picture = Image.fromarray(to_sdr(np.asarray(rgb)))
    picture.resize((meta["width"] // 2, meta["height"] // 2), Image.Resampling.BILINEAR).save(args.look)
    print(f"{clock()} {args.look} (the game in front: {game_in_front()})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out_dir", nargs="?")
    parser.add_argument("--route", help="the steps, comma-separated")
    parser.add_argument("--film", default="", metavar="NAME", help="film the route into the ini's DumpFolder")
    parser.add_argument("--every", type=int, default=2, help="with --film: every N-th present (default 2)")
    parser.add_argument("--scale", type=int, default=4, help="with --film: 1/N size (default 4)")
    parser.add_argument("--toggles", default="", help="with --film: the capture step's toggles, e.g. enabled=0")
    parser.add_argument("--crop", default="", metavar="X0,Y0,X1,Y1", help="with --film: that box of the picture alone")
    parser.add_argument("--label", default="", help="a name for the run, kept in route.json")
    parser.add_argument("--lead", type=float, default=2.0, help="seconds recorded before and after the route")
    parser.add_argument("--analyse-only", action="store_true")
    parser.add_argument("--look", metavar="PNG")
    parser.add_argument("--keys", default="", help="with --look: keys pressed first")
    parser.add_argument("--gap", type=float, default=2.0)
    parser.add_argument("--settle", type=float, default=1.0)
    args = parser.parse_args()
    if args.look:
        if args.route or args.film or args.out_dir:
            parser.error("--look runs no route and films nothing: it takes --keys, --gap and --settle alone")
        if not game_running():
            sys.exit("the game is not running")
        look(args)
        return
    if not args.out_dir:
        parser.error("OUT_DIR is required")
    if args.analyse_only:
        analyse(args.out_dir)
        return
    steps = parse_route(args.route or "")
    if not game_running():
        sys.exit("the game is not running")
    if not os.path.exists(PRESENTMON):
        sys.exit(f"PresentMon not found: {PRESENTMON}")
    os.makedirs(args.out_dir, exist_ok=True)
    log_start = os.path.getsize(LOG) if os.path.exists(LOG) else 0
    route = {"label": args.label, "route": args.route, "steps": [], "film": args.film, "qpc_frequency": qpc_frequency()}
    csv_path = os.path.join(args.out_dir, "presentmon.csv")
    dark = not monitor_on()
    if dark:
        print(f"{clock()} {NO_MONITOR}: the ray tracing's own Frame spikes lines time this run", flush=True)
    pm = start_presentmon(csv_path)
    route["presentmon"] = clock()
    behind_steps: list[str] = []
    filming = False
    film_offset = 0
    try:
        time.sleep(3.0)  # its trace session started
        if not bring_game_to_front():
            print("the game did not come in front", flush=True)
        for _ in range(2):  # a start that records nothing is given up and made again, twice at most
            if dark or (os.path.exists(csv_path) and os.path.getsize(csv_path) > 0):
                break
            print(f"{clock()} PresentMon wrote no frame in its first 3 s: stopped and started again", flush=True)
            stop_presentmon(pm)
            pm = start_presentmon(csv_path)
            route["presentmon"] = clock()
            time.sleep(3.0)
        if args.film:
            seconds = sum(float(s.get("seconds", 1.0)) for s in steps) + 2 * args.lead + 5
            crop = [int(v) for v in args.crop.split(",")] if args.crop else []
            route["film_folder"] = ini_value("DumpFolder")
            # More frames than the route can have (it is cancelled at its end), but no more than the drive has room for.
            frames, frame_bytes = film_frames(seconds, args.every, args.scale, crop, route["film_folder"])
            toggles = f",{args.toggles}" if args.toggles else ""
            if crop:
                toggles += ",x0={},y0={},x1={},y1={}".format(*crop)
            if frames < seconds * 30 / args.every:
                print(
                    f"{clock()} film {args.film}: NOT started, the drive has room for {frames} frames of "
                    f"{frame_bytes / 1e6:.0f} MB only (it keeps {FILM_KEEP_FREE >> 30} GB free): film a box (--crop)",
                    flush=True,
                )
            else:
                film_offset = os.path.getsize(LOG)
                started = start_capture(f"{args.film}:{frames}:2:every={args.every},scale={args.scale}{toggles}")
                filming = started is not None
                print(
                    f"{clock()} film {args.film}: {'started' if filming else 'NOT started'} "
                    f"(at most {frames} frames of {frame_bytes / 1e6:.0f} MB)",
                    flush=True,
                )
        time.sleep(args.lead)
        for step in steps:
            behind = [0.0]
            entry = {"step": step["step"], "start": clock(), "qpc": [qpc(), 0]}
            print(f"{entry['start']} {step['step']}", flush=True)
            play(step, behind)
            entry["end"] = clock()
            entry["qpc"][1] = qpc()
            entry["behind_seconds"] = round(behind[0], 2)
            if behind[0] > 0:
                behind_steps.append(str(step["step"]))
            route["steps"].append(entry)
        time.sleep(args.lead)
    finally:
        for vk in [ord(c) for c in "WASD"] + [VK_SHIFT]:  # nothing stays held, whatever happened
            user32.keybd_event(vk, user32.MapVirtualKeyW(vk, 0), 2, 0)
        if filming:  # the capture key again ends the film; what it holds stays (its json says how many frames)
            print(f"{clock()} film ended: {end_film(film_offset)}", flush=True)
        route["stopped"] = clock()
        stop_presentmon(pm)
        json.dump(route, open(os.path.join(args.out_dir, "route.json"), "w"), indent=1)
    time.sleep(11.0)  # the add-ons' log window of the route's last seconds
    if os.path.exists(LOG):
        with open(LOG, "rb") as f:
            f.seek(log_start if os.path.getsize(LOG) >= log_start else 0)
            open(os.path.join(args.out_dir, "reshade.log"), "wb").write(f.read())
    analyse(args.out_dir)
    if behind_steps:
        print(f"The game was not in front during: {', '.join(behind_steps)}. Redo the run.")
        sys.exit(2)


if __name__ == "__main__":
    main()
