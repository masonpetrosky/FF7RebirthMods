"""Runs the installed ini's CaptureSequence once in game and waits for it: capture_run.py [--key VK] [--timeout S]

Presses the capture key (CaptureKey, 220 = '\\' in the test sessions' ini) once the game is in front with no modifier
held, then follows ReShade.log until the frame capturer logs "Capture done" (its steps written into the ini's
DumpFolder, src/frame_capture.hpp), a rejection or a cancel, or the time runs out. Prints the capturer's lines and
exits 0 only when the capture is done without errors. `tools/frame_capture.py <DumpFolder's capture folder>` then
decodes the steps.
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "FF7RebirthMods", "tools"))
from perf_session import game_running, tap  # noqa: E402

LOG = (r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64"
       r"\ReShade.log")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--key", type=lambda v: int(v, 0), default=220)
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()
    if not game_running():
        sys.exit("the game is not running")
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
                print(line.split("| ", 2)[-1] if "| " in line else line)
            if "Capture done" in line:
                sys.exit(0 if "error" not in line else 1)
            if "Frame capture rejected" in line or "Frame capture sequence rejected" in line or \
                    "Frame capture cancelled" in line:
                sys.exit(1)
        seen = len(lines)
        time.sleep(0.5)
    sys.exit("timed out waiting for the capture")


if __name__ == "__main__":
    main()
