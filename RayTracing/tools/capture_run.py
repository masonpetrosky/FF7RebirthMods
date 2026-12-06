"""Runs the installed ini's CaptureSequence once in game and waits for it:
capture_run.py [--key VK] [--timeout S] [--press-at STEP=VK ...] [--press-after VK] [--presentmon CSV]

Presses the capture key (CaptureKey, 220 = '\\' in the test sessions' ini) once the game is in front with no modifier
held, then follows ReShade.log until the frame capturer logs "Capture done" (its steps written into the ini's
DumpFolder, src/frame_capture.hpp), a rejection or a cancel, or the time runs out. Prints the capturer's lines and
exits 0 only when the capture is done without errors. `tools/frame_capture.py <DumpFolder's capture folder>` then
decodes the steps. --press-at presses a key of the game's as a step starts (its "Frame capture step i/n: STEP" line;
e.g. `--press-at menu_skips=0x1B`, Esc, the game's main menu and pause, for steps in the pause menu, session 93), and
--press-after one once the capture is done (Esc again to close it). --presentmon records PresentMon (FF7RebirthMods'
perf_session.py's) into CSV from before the key until the capture is done, for `tools/step_costs.py --presentmon`.
"""
import argparse
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "FF7RebirthMods", "tools"))
from perf_session import GAME, PRESENTMON, SESSION, game_running, tap  # noqa: E402

LOG = (r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64"
       r"\ReShade.log")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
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
    pm = None
    if args.presentmon:
        if not os.path.exists(PRESENTMON):
            sys.exit(f"PresentMon not found: {PRESENTMON}")
        os.makedirs(os.path.dirname(os.path.abspath(args.presentmon)), exist_ok=True)
        pm = subprocess.Popen([PRESENTMON, "--process_name", GAME, "--output_file", args.presentmon, "--qpc_time",
                               "--no_console_stats", "--session_name", SESSION, "--stop_existing_session"],
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(3.0)  # its trace session started
        print(f"{time.strftime('%H:%M:%S')} PresentMon recording into {args.presentmon}", flush=True)
    try:
        run(args, press_at)
    finally:
        if pm is not None:
            subprocess.run([PRESENTMON, "--terminate_existing_session", "--session_name", SESSION],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            try:
                pm.wait(timeout=15)
            except subprocess.TimeoutExpired:
                pm.kill()
            print(f"{time.strftime('%H:%M:%S')} PresentMon stopped", flush=True)


def run(args, press_at):
    """Presses the capture key and follows the log; exits (SystemExit) with the capture's outcome."""
    start = os.path.getsize(LOG)
    if not tap(args.key, False, 30):
        sys.exit("the game never came to the front (or a modifier stayed held)")
    deadline = time.time() + args.timeout
    seen = 0
    while time.time() < deadline:
        with open(LOG, "rb") as f:
            f.seek(start)
            lines = f.read().decode("utf-8", "replace").splitlines()
        for line in lines[seen:]:
            if "Frame capture" in line or "Capture done" in line:
                print(line.split("| ", 2)[-1] if "| " in line else line, flush=True)
            for step, vk in press_at.items():
                if f": {step} (" in line and "Frame capture step " in line:
                    ok = tap(vk, False, 30)
                    print(f"{time.strftime('%H:%M:%S')} pressed {vk} (0x{vk:02X}) as {step} started"
                          + ("" if ok else ": NOT PRESSED, the game never came to the front"), flush=True)
            if "Capture done" in line:
                if args.press_after is not None:
                    tap(args.press_after, False, 30)
                    print(f"{time.strftime('%H:%M:%S')} pressed {args.press_after} (0x{args.press_after:02X}) after the "
                          "capture", flush=True)
                sys.exit(0 if "error" not in line else 1)
            if "Frame capture rejected" in line or "Frame capture sequence rejected" in line or \
                    "Frame capture cancelled" in line:
                sys.exit(1)
        seen = len(lines)
        time.sleep(0.5)
    sys.exit("timed out waiting for the capture")


if __name__ == "__main__":
    main()
