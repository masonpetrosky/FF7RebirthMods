"""The lighting's key in play: with the lighting off the game has its own DLSS back, on again it returns whole
(shared analysis Python).

tools/check_lighting_key.py FOLDER [--mode default|rt|pt] [--start-off] [--read]

One session in Kalm, F2 pressed four times, STAY seconds apart, a picture before each press. After each press the log's
windows of a second must say, once SETTLE seconds have gone by: off, that no DLSS evaluation went to Ray Reconstruction
and none of our passes ran; on, that all of them did and ours ran. Nothing may report Ray Reconstruction as missing.
Prints what a frame took in every state. --start-off: the lighting unchecked before the start (its first press is the
first time it runs in that session, and until then Ray Reconstruction must not have run at all). --read: only reads the
log of a session made before.
"""

import argparse
import re
import sys
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).resolve().parent))
import shared_python  # noqa: F401

# isort: split
import cabin_sweep
import check_cabin
import check_place
import drive

SAVE = check_cabin.ROOT / "build/test_saves/kalm_ch2_start.sav"
PRESSES = 4
STAY = 14.0
SETTLE = 4.0  # after a press (a start of the lighting in play takes about two)
CLOCK = r"^(\d\d):(\d\d):(\d\d):(\d{3}).*?"
WINDOW = re.compile(CLOCK + r"DLSS this window: (\d+) evaluations, (\d+) by Ray Reconstruction", re.M)
FRAME = re.compile(CLOCK + r"The frame: ([\d.]+) ms a present", re.M)
OURS = re.compile(CLOCK + r"GPU time of our work: ([\d.]+) ms a present", re.M)
PRESSED = re.compile(CLOCK + r"Ray Reconstruction (on\.|off: the game's DLSS)", re.M)
RUNS = re.compile(CLOCK + r"Ray Reconstruction runs: ray tracing available", re.M)
FIRST = re.compile(CLOCK + r"Ray Reconstruction: first evaluation", re.M)
MISSING = re.compile(r"Ray tracing (?:waits for|off until) Ray Reconstruction.*")


def seconds(match):
    h, m, s, ms = map(int, match.groups()[:4])
    return 3600 * h + 60 * m + s + ms / 1000


def judge(text, start_off):
    """What is wrong with the session, and what a frame took in each state."""
    switches = [(seconds(m), m[5].startswith("on")) for m in PRESSED.finditer(text)]
    # NPC Motion starts with it on until Ray Tracing has read its settings: the presses are the last ones.
    if len(switches) < PRESSES:
        return [f"{len(switches)} switches of Ray Reconstruction for {PRESSES} presses"], []
    presses = switches[-PRESSES:]
    wanted = [start_off == (k % 2 == 0) for k in range(PRESSES)]
    wrong = [f"press {k + 1} left it {'on' if on else 'off'}" for k, (_, on) in enumerate(presses) if on != wanted[k]]
    wrong += MISSING.findall(text)
    windows = [(seconds(m), int(m[5]), int(m[6])) for m in WINDOW.finditer(text)]
    frames = [(seconds(m), float(m[5])) for m in FRAME.finditer(text)]
    ours = [(seconds(m), float(m[5])) for m in OURS.finditer(text)]
    if start_off and any(seconds(m) < presses[0][0] for m in FIRST.finditer(text)):
        wrong.append("Ray Reconstruction ran before the lighting was switched on")
    states = []
    ends = [at for at, _ in presses[1:]] + [presses[-1][0] + STAY - 1]
    begins = [(presses[0][0] - STAY + SETTLE, not wanted[0]), *((at + SETTLE, on) for at, on in presses)]
    for k, ((begin, on), end) in enumerate(zip(begins, [presses[0][0], *ends], strict=True)):
        if start_off and k == 0:  # (nothing of ours has started: no windows yet)
            continue
        name = f"{'before' if k == 0 else f'after press {k}'}: lighting {'on' if on else 'off'}"
        counts = [(dlss, by_rr) for at, dlss, by_rr in windows if begin < at < end]
        worked = [ms for at, ms in ours if begin < at < end]
        took = [ms for at, ms in frames if begin < at < end]
        if len(counts) < 3 or not took:
            wrong.append(f"{name}: only {len(counts)} windows")
            continue
        if any(by_rr < dlss - 2 if on else by_rr for dlss, by_rr in counts):
            wrong.append(f"{name}: evaluations (all, by Ray Reconstruction) {counts}")
        if on != (bool(worked) and min(worked) > 0.5):
            wrong.append(f"{name}: our work took {worked} ms")
        states.append((name, median(took), median(worked) if worked else 0.0))
    for at, on in presses:
        back = [seconds(m) - at for m in RUNS.finditer(text) if seconds(m) >= at] if on else []
        if on and (not back or back[0] > SETTLE):
            wrong.append(f"no light {SETTLE:.0f} s after it was switched on")
        elif on:
            states.append((f"the light back {back[0]:.2f} s after the press", 0.0, 0.0))
    return wrong, states


def session(args):
    settings = cabin_sweep.lighting_settings(args.mode)
    if args.start_off:
        settings |= {"Enabled": "0"}

    def run(started):
        drive.carry_out(started, args.folder, "0", [f"wait={STAY}"])
        for k in range(PRESSES):
            drive.carry_out(started, args.folder, str(k + 1), ["f2", f"wait={STAY}"])
        return True

    return check_place.replay(args.folder, SAVE, run, settings)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--mode", choices=("default", "rt", "pt"), default="default")
    parser.add_argument("--start-off", action="store_true")
    parser.add_argument("--read", action="store_true")
    args = parser.parse_args()
    played = args.read or session(args)
    wrong, states = judge((args.folder / "ReShade.log").read_text(encoding="utf-8", errors="replace"), args.start_off)
    for name, frame, ours in states:
        print(f"{name}" + (f": a frame {frame:.2f} ms ({1000 / frame:.0f} a second), ours {ours:.2f}" if frame else ""))
    for what in wrong:
        print(f"WRONG {what}")
    print("PASS" if played and not wrong else "FAILED")
    return 0 if played and not wrong else 1


if __name__ == "__main__":
    sys.exit(main())
