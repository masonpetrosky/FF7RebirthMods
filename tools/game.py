"""The game started and closed for a test session: game.py start [--title] [--plain] [--world-timeout S] [--settle S]
                                                   game.py close [--force]
                                                   game.py status

start   refuses when the game already runs (it may be the user's own play: left alone). Starts it through Steam,
        waits for the ray tracing's device line in ReShade.log, then from the title screen loads the newest save
        (Enter three times, four seconds apart: the title's prompt, Continue, its confirmation) and waits for the
        world (the ray tracing's lamp line with local lights drawn). --title stops at the title screen. The game's
        process id goes to build/game_session.json: close closes only a game this script started. --settle S waits
        that long in the world before it returns: for half a minute after a load the game streams from the drive, and
        a full-size film begun then waits on its writer (2026-12-09: two presents of half a second, and the film
        cancelled itself with "the drive did not keep up"; the same drive idle wrote 1.5 GB a second). Use 45 before
        a film. --plain is for the game without our add-on (a control run: the add-on's file renamed away while the
        game is closed, to see what of a route's slow frames is the game's own): no line of the ray tracing's is
        there to wait for, so the device is ReShade's own line (3 s before ours) and the world is taken on the clock,
        12 s after the third Enter (with the add-on it came 4 s after it on 2026-12-09).
close   asks the game's window to close (no key is sent) and waits for the process to end; --force ends it after 60 s.
        Refuses a game this script did not start. Says so when Windows recorded the exit as a crash (an Application
        Error event: crash_offset.py names its offset), and then exits with code 3: the game is closed, but something
        of ours or the game's failed on the way out (2026-12-09: our add-on had aborted at every exit for days,
        unnoticed).
status  whether the game runs, whether this script started it, whether it is in front.

No Esc is ever sent (the Claude app takes a system-wide Esc as its Stop). Exit code 0: done; 1: not done, said why;
3: closed, its exit recorded as a crash.
"""

import argparse
import ctypes
import json
import os
import re
import subprocess
import sys
import time
from ctypes import wintypes

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import crash_offset
from perf_session import GAME, GAME_DIR, bring_game_to_front, game_in_front, game_running, game_windows, tap

user32 = ctypes.WinDLL("user32", use_last_error=True)
LOG = os.path.join(GAME_DIR, "ReShade.log")
MARKER = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "build", "game_session.json")
STEAM_URL = "steam://rungameid/2909400"
DEVICE_LINE = "Ray Tracing: Device"
PLAIN_DEVICE_LINE = "Redirecting D3D12CreateDevice"  # ReShade's own, 3 s before the ray tracing's
WORLD_LINE = re.compile(r"Lamps \(at the probes' hits\): local light draws [1-9]")
WM_CLOSE = 0x0010


def now():
    return time.strftime("%H:%M:%S")


def game_pids():
    out = subprocess.run(
        ["tasklist", "/FI", f"IMAGENAME eq {GAME}", "/NH", "/FO", "CSV"], capture_output=True, text=True
    ).stdout
    return sorted(int(line.split('","')[1]) for line in out.splitlines() if line.lower().startswith(f'"{GAME}"'))


def ours():
    """True when the running game is the one this script started."""
    try:
        marker = json.load(open(MARKER, encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return bool(set(marker.get("pids", [])) & set(game_pids()))


def log_since(started):
    """ReShade.log's text if the game wrote it after `started` (ReShade starts the file afresh at each launch)."""
    try:
        if os.path.getmtime(LOG) < started:
            return ""
        return open(LOG, encoding="utf-8", errors="replace").read()
    except OSError:
        return ""


def wait_for(started, found, timeout, what):
    end = time.time() + timeout
    while time.time() < end:
        if found(log_since(started)):
            print(f"{now()} {what}", flush=True)
            return True
        if not game_running() and time.time() - started > 60:
            print(f"{now()} the game is not running", flush=True)
            return False
        time.sleep(1.0)
    print(f"{now()} not within {timeout:.0f} s: {what}", flush=True)
    return False


def start(args):
    if game_running():
        print(
            f"the game already runs ({'started by this script' if ours() else 'not started by this script'}): "
            "nothing started"
        )
        return 1
    started = time.time()
    os.startfile(STEAM_URL)
    print(f"{now()} started through Steam", flush=True)
    device_line, said = (
        (PLAIN_DEVICE_LINE, "ReShade has the game's device")
        if args.plain
        else (DEVICE_LINE, "the ray tracing has its device")
    )
    if not wait_for(started, lambda text: device_line in text, 240, said):
        return 1
    os.makedirs(os.path.dirname(MARKER), exist_ok=True)
    json.dump({"pids": game_pids(), "started": time.strftime("%Y-%m-%d %H:%M:%S")}, open(MARKER, "w"))
    if args.title:
        return 0
    time.sleep(19.0 if args.plain else 16.0)  # the logos, to the title's prompt
    if not bring_game_to_front():
        print(f"{now()} the game did not come in front", flush=True)
    for press in range(3):
        if not tap(0x0D, False, 30):
            print(f"{now()} Enter {press + 1} not sent: the game was not in front", flush=True)
            return 1
        print(f"{now()} Enter {press + 1}", flush=True)
        time.sleep(4.0)
    if args.plain:
        time.sleep(12.0)
        print(f"{now()} in the world by the clock (no line of the ray tracing's to say so)", flush=True)
    elif not wait_for(started, lambda text: WORLD_LINE.search(text) is not None, args.world_timeout, "in the world"):
        return 1
    time.sleep(5.0)  # the fade in
    if args.settle > 0:
        print(f"{now()} in the world; {args.settle:.0f} s for its loading to settle", flush=True)
        time.sleep(args.settle)
    print(f"{now()} the game in front: {game_in_front()}", flush=True)
    return 0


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


def close(args):
    if not game_running():
        print("the game is not running")
        return 0
    if not ours():
        print("the running game was not started by this script (the user's own?): left alone")
        return 1
    asked = time.time()
    for hwnd in game_windows():
        user32.PostMessageW(wintypes.HWND(hwnd), WM_CLOSE, 0, 0)
    end = time.time() + 60
    while time.time() < end:
        if not game_running():
            print(f"{now()} the game closed")
            return exit_crash(asked)
        time.sleep(1.0)
    if args.force:
        subprocess.run(["taskkill", "/F", "/IM", GAME], capture_output=True)
        time.sleep(3.0)
        print(f"{now()} the game did not close in 60 s and was ended: running now {game_running()}")
        return 1 if game_running() else 0
    print(f"{now()} the game did not close in 60 s (close --force ends it)")
    return 1


def status(_args):
    print(f"running {game_running()} (pids {game_pids()}), started by this script {ours()}, in front {game_in_front()}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    start_parser = commands.add_parser("start")
    start_parser.add_argument("--title", action="store_true", help="stop at the title screen")
    start_parser.add_argument("--plain", action="store_true", help="the game without our add-on: no line of ours")
    start_parser.add_argument("--world-timeout", type=float, default=240.0)
    start_parser.add_argument("--settle", type=float, default=0.0, help="seconds in the world before returning")
    close_parser = commands.add_parser("close")
    close_parser.add_argument("--force", action="store_true")
    commands.add_parser("status")
    args = parser.parse_args()
    sys.exit({"start": start, "close": close, "status": status}[args.command](args))


if __name__ == "__main__":
    main()
