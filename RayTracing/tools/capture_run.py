"""Runs the installed ini's CaptureSequence once in game and waits for it:
capture_run.py [--sequence SPEC] [--key VK] [--timeout S] [--press-at STEP=VK ...] [--press-after VK] [--presentmon CSV]

--sequence writes SPEC into the installed ini as its CaptureSequence first (the add-on re-reads it at each capture
key), so a session takes differently named captures one after another without the game restarting.

Presses the capture key (CaptureKey, 220 = '\\' in the test sessions' ini) once the game is in front with no modifier
held, then follows ReShade.log until the frame capturer logs "Capture done" (its steps written into the ini's
DumpFolder, src/gpu/frame_capture.hpp), a rejection or a cancel, or the time runs out. Prints the capturer's lines and
exits 0 only when the capture is done without errors. `tools/frame_capture.py <DumpFolder's capture folder>` then
decodes the steps. --press-at presses a key of the game's as a step starts (its "Frame capture step i/n: STEP" line;
e.g. `--press-at menu_skips=0x1B`, Esc, the game's main menu and pause, for steps in the pause menu, session 93), and
--press-after one once the capture is done (Esc again to close it). --presentmon records PresentMon (FF7RebirthMods'
perf_session.py's) into CSV from before the key until the capture is done, for `tools/step_costs.py --presentmon`.
The game is brought in front once, before the capture key, and never again: once the capture runs, a window that takes
the front is the user's and stays (session 93: a keeper that pulled the game back fought the user in the Claude app).
Instead every change of the front is printed with the step it fell in, and a step during which the game was behind,
even for a moment, is named at the end and the exit code is 2: redo it. Behind, the game runs at 10-18 frames a second
(session 92) and a key pressed in that moment is lost (session 93's first menu run: its Esc went in the second the
Claude app took the front, and its "menu" frames show the bar).
"""

import argparse
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import installed_ini
from perf_session import GAME, PRESENTMON, SESSION, bring_game_to_front, game_in_front, game_running, tap

LOG = (
    r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64"
    r"\ReShade.log"
)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sequence", help="the CaptureSequence to write into the installed ini first")
    parser.add_argument("--key", type=lambda v: int(v, 0), default=220)
    parser.add_argument("--timeout", type=float, default=120)
    parser.add_argument("--press-at", action="append", default=[], metavar="STEP=VK")
    parser.add_argument("--press-after", type=lambda v: int(v, 0))
    parser.add_argument("--presentmon", metavar="CSV")
    args = parser.parse_args()
    press_at = {}
    for item in args.press_at:
        step, _, vk = item.partition("=")
        press_at[step] = int(vk, 0)
    if not game_running():
        sys.exit("the game is not running")
    if args.sequence:
        installed_ini.set_value(installed_ini.RAY_TRACING, "CaptureSequence", args.sequence)
    pm = None
    if args.presentmon:
        if not os.path.exists(PRESENTMON):
            sys.exit(f"PresentMon not found: {PRESENTMON}")
        os.makedirs(os.path.dirname(os.path.abspath(args.presentmon)), exist_ok=True)
        pm = subprocess.Popen(
            [
                PRESENTMON,
                "--process_name",
                GAME,
                "--output_file",
                args.presentmon,
                "--qpc_time",
                "--no_console_stats",
                "--session_name",
                SESSION,
                "--stop_existing_session",
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        time.sleep(3.0)  # its trace session started
        print(f"{time.strftime('%H:%M:%S')} PresentMon recording into {args.presentmon}", flush=True)
    try:
        run(args, press_at)
    finally:
        if pm is not None:
            subprocess.run(
                [PRESENTMON, "--terminate_existing_session", "--session_name", SESSION],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            try:
                pm.wait(timeout=15)
            except subprocess.TimeoutExpired:
                pm.kill()
            print(f"{time.strftime('%H:%M:%S')} PresentMon stopped", flush=True)


def now():
    return time.strftime("%H:%M:%S")


def run(args, press_at):
    """Presses the capture key and follows the log; exits (SystemExit) with the capture's outcome: 0 done, 1 an error,
    rejection or cancel, 2 done but with steps taken while the game was behind."""
    start = os.path.getsize(LOG)
    if not game_in_front():
        ok = bring_game_to_front()
        print(
            f"{now()} the game was not in front before the capture key: "
            + ("brought it" if ok else "COULD NOT bring it"),
            flush=True,
        )
    if not tap(args.key, False, 30):
        sys.exit("the game never came to the front (or a modifier stayed held)")
    deadline = time.time() + args.timeout
    seen = 0
    step = None  # the step being taken: its start line seen, the next one's (or "Capture done") not yet
    behind_steps = []  # steps during which the game was behind at least once
    in_front = True
    outcome = None
    while outcome is None and time.time() < deadline:
        with open(LOG, "rb") as f:
            f.seek(start)
            lines = f.read().decode("utf-8", "replace").splitlines()
        for line in lines[seen:]:
            if "Frame capture" in line or "Capture done" in line:
                print(line.split("| ", 2)[-1] if "| " in line else line, flush=True)
            started = re.search(r"Frame capture step \d+/\d+: (.+?) \(", line)
            if started:
                step = started.group(1)
                if not in_front and step not in behind_steps:
                    behind_steps.append(step)
                if step in press_at:
                    vk = press_at[step]
                    if not game_in_front() and step not in behind_steps:
                        behind_steps.append(step)  # tap waits for the front: the key goes in late
                    ok = tap(vk, False, 30)
                    print(
                        f"{now()} pressed {vk} (0x{vk:02X}) as {step} started"
                        + ("" if ok else ": NOT PRESSED, the game never came to the front"),
                        flush=True,
                    )
            if "Capture done" in line:
                step = None
                if args.press_after is not None:
                    ok = tap(args.press_after, False, 30)
                    print(
                        f"{now()} pressed {args.press_after} (0x{args.press_after:02X}) after the capture"
                        + ("" if ok else ": NOT PRESSED, the game never came to the front"),
                        flush=True,
                    )
                outcome = 0 if "error" not in line else 1
                break
            if (
                "Frame capture rejected" in line
                or "Frame capture sequence rejected" in line
                or "Frame capture cancelled" in line
            ):
                outcome = 1
                break
        seen = len(lines)
        front = game_in_front()
        if front != in_front:
            print(
                f"{now()} the game went "
                + ("back in front" if front else "behind")
                + (f" during {step}" if step else ""),
                flush=True,
            )
            in_front = front
        if not front and step is not None and step not in behind_steps:
            behind_steps.append(step)
        if outcome is None:
            time.sleep(0.25)
    if outcome is None:
        sys.exit("timed out waiting for the capture")
    if behind_steps:
        print(f"{now()} steps taken while the game was behind, redo them: {', '.join(behind_steps)}", flush=True)
        sys.exit(2 if outcome == 0 else outcome)
    sys.exit(outcome)


if __name__ == "__main__":
    main()
