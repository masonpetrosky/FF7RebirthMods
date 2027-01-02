"""The lighting's key in play: with the lighting off the game has its own DLSS back, on again it returns whole
(shared analysis Python).

tools/check_lighting_key.py FOLDER [--mode default|rt|pt] [--start-off] [--read]
                                  [--addon BUILD] [--device-profile FILE]

One session in Kalm, F2 pressed four times, STAY seconds apart, a picture before each press. After each press the log's
windows of a second must say, once SETTLE seconds have gone by: off, that no DLSS evaluation went to Ray Reconstruction
and none of our passes ran; on, that all of them did and ours ran. Nothing may report Ray Reconstruction as missing.
Report renderer readiness and the first confirmed scene fit separately. A ready renderer can still be showing
the game's lighting while it rebuilds geometry. Prints what a frame took in every state.
--start-off: the lighting unchecked before the start (its first press is the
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
import check_lighting_modes as modes
import check_place
import drive

SAVE = check_cabin.ROOT / "build/test_saves/kalm_ch2_start.sav"
PRESSES = 4
STAY = 14.0
SETTLE = 4.0  # from the RR switch to both availability and the first confirmed fit
CLOCK = r"^(\d\d):(\d\d):(\d\d):(\d{3}).*?"
WINDOW = re.compile(CLOCK + r"DLSS this window: (\d+) evaluations, (\d+) by Ray Reconstruction", re.M)
FRAME = re.compile(CLOCK + r"The frame: ([\d.]+) ms a present", re.M)
OURS = re.compile(CLOCK + r"GPU time of our work: ([\d.]+) ms a present", re.M)
PRESSED = re.compile(CLOCK + r"Ray Reconstruction (on\.|off: the game's DLSS)", re.M)
RUNS = re.compile(CLOCK + r"Ray Reconstruction runs: ray tracing available", re.M)
FIT = re.compile(CLOCK + r"Our scene started fitting the view:", re.M)
FIT_REPORT = re.compile(CLOCK + r"Our scene fits the view: judged to fit [1-9]\d* times this window", re.M)
FIRST = re.compile(CLOCK + r"Ray Reconstruction: first evaluation", re.M)
MISSING = re.compile(r"Ray tracing (?:waits for|off until) Ray Reconstruction.*")


def seconds(match):
    h, m, s, ms = map(int, match.groups()[:4])
    return 3600 * h + 60 * m + s + ms / 1000


def judge(text, start_off, mode=None):
    """What is wrong with the session, and what a frame took in each state."""
    switches = list(PRESSED.finditer(text))
    # NPC Motion starts with it on until Ray Tracing has read its settings: the presses are the last ones.
    if len(switches) < PRESSES:
        return [f"{len(switches)} switches of Ray Reconstruction for {PRESSES} presses"], []
    zero = seconds(switches[-PRESSES])

    def when(m):
        return cabin_sweep.elapsed(seconds(m), zero)

    presses = [(when(m), m[5].startswith("on")) for m in switches[-PRESSES:]]
    wanted = [start_off == (k % 2 == 0) for k in range(PRESSES)]
    wrong = [f"press {k + 1} left it {'on' if on else 'off'}" for k, (_, on) in enumerate(presses) if on != wanted[k]]
    wrong += MISSING.findall(text)
    if mode is not None:
        requested = {"default": "rt_xxpp", "rt": "rt_pppp", "pt": "pt_p"}[mode]
        expected = [modes.description(requested if on else "game") for on in wanted]
        profiles = re.findall(r"Ray Tracing: Lighting: ([^\r\n]+)\.", text)[-PRESSES:]
        if profiles != expected:
            wrong.append(f"expected {expected}, saw {profiles}")
    windows = [(when(m), int(m[5]), int(m[6])) for m in WINDOW.finditer(text)]
    if start_off and windows:
        # The first report includes all DLSS evaluations from launch, even before F2.
        # Keep the independent first-evaluation check and the activation deadline below.
        windows = windows[1:]
    frames = [(when(m), float(m[5])) for m in FRAME.finditer(text)]
    ours = [(when(m), float(m[5])) for m in OURS.finditer(text)]
    if start_off and any(when(m) < presses[0][0] for m in FIRST.finditer(text)):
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
        if any(dlss <= 0 or by_rr > dlss or (by_rr < dlss - 2 if on else by_rr != 0) for dlss, by_rr in counts):
            wrong.append(f"{name}: evaluations (all, by Ray Reconstruction) {counts}")
        if not worked or any((ms > 0.5) != on for ms in worked):
            wrong.append(f"{name}: our work took {worked} ms")
        states.append((name, median(took), median(worked) if worked else 0.0))
    for index, ((at, on), end) in enumerate(zip(presses, ends, strict=True), 1):
        if not on:
            continue
        ready = next((when(m) for m in RUNS.finditer(text) if at <= when(m) < end), None)
        if ready is None:
            wrong.append(f"press {index}: renderer never became available")
            continue
        states.append((f"press {index}: renderer available after {ready - at:.2f} s", 0.0, 0.0))
        fit = next((when(m) for m in FIT.finditer(text) if ready <= when(m) < end), None)
        report = next((when(m) for m in FIT_REPORT.finditer(text) if ready <= when(m) < end), None)
        if report is not None and (fit is None or report < fit):
            fit = report
        if fit is not None:
            states.append((f"press {index}: scene fit confirmed after {fit - at:.2f} s", 0.0, 0.0))
        if fit is None or fit - at > SETTLE:
            wrong.append(f"press {index}: no confirmed fit within {SETTLE:.0f} s")
    return wrong, states


def session(args):
    settings = cabin_sweep.lighting_settings(args.mode)
    settings.update({"ToggleKey": "113", "ShowState": "1", "FrameLimit/DynamicFG": "0", "FrameLimit/Limit": "0"})
    if args.start_off:
        settings |= {"Enabled": "0"}

    def run(started):
        drive.carry_out(started, args.folder, "0", [f"wait={STAY}"])
        for k in range(PRESSES):
            drive.carry_out(started, args.folder, str(k + 1), ["f2", f"wait={STAY}"])
        return True

    return check_place.replay(args.folder, SAVE, run, settings, addon=args.addon, device_profile=args.device_profile)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--mode", choices=("default", "rt", "pt"), default="default")
    parser.add_argument("--start-off", action="store_true")
    parser.add_argument("--read", action="store_true")
    parser.add_argument("--addon", type=Path, help="Use this build temporarily during the replay")
    parser.add_argument("--device-profile", type=Path, help="Use this graphics profile temporarily during the replay")
    args = parser.parse_args()
    if args.read and (args.addon or args.device_profile):
        parser.error("Cannot change the build or profile when reading a saved log")
    played = args.read or session(args)
    wrong, states = judge(
        (args.folder / "ReShade.log").read_text(encoding="utf-8", errors="replace"), args.start_off, args.mode
    )
    for name, frame, ours in states:
        print(f"{name}" + (f": a frame {frame:.2f} ms ({1000 / frame:.0f} a second), ours {ours:.2f}" if frame else ""))
    for what in wrong:
        print(f"WRONG {what}")
    print("PASS" if played and not wrong else "FAILED")
    return 0 if played and not wrong else 1


if __name__ == "__main__":
    sys.exit(main())
