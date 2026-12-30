"""Score the Chapter 12 water factorial in lighting-tests.md using the recorded clocks.

Each mode has a PresentMon QPC CSV and a MODE-clock.json with start and end
from bench_lighting.clock() and the sequence string. No live clock is needed.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import bench_lighting
import cabin_sweep
import check_place
import drive
import film
import game
import numpy as np
import perf_session as perf
from measurements import water_motion

# Each treatment occurs once per position. Each directed transition occurs
# once inside the four blocks. Neither toggle changes allocation size.
ORDER = ("abdc", "bcad", "cdba", "dacb")
TESTS = {"a": 32769, "b": 32768, "c": 1, "d": 0}


def sequence(mode):
    if mode not in ("rt", "pt"):
        raise ValueError("expected rt or pt")
    return ";".join(
        f"{mode}{block}{cell}:1:610:x0=0,y0=0,x1=32,y1=32,path_traced={int(mode == 'pt')},"
        f"reflections=1,capture_test={TESTS[cell]}"
        for block, order in enumerate(ORDER)
        for cell in order
    )


def record_mode(started, folder, mode):
    drive.in_front()
    session = f"RiverTrial-{os.getpid()}-{mode}"
    csv = folder / f"{mode}.csv"
    info = {"sequence": sequence(mode), "start": bench_lighting.clock()}
    pm = subprocess.Popen(
        [
            perf.PRESENTMON,
            "--process_name",
            perf.GAME,
            "--output_file",
            str(csv),
            "--qpc_time",
            "--no_console_stats",
            "--session_name",
            session,
            "--timed",
            "350",
            "--terminate_after_timed",
        ],
        stdout=subprocess.DEVNULL,
    )
    try:
        time.sleep(4)
        if pm.poll() is not None or not csv.is_file():
            raise RuntimeError("PresentMon did not start recording the game")
        drive.capture(started, info["sequence"])
        time.sleep(1)
        info["end"] = bench_lighting.clock()
        (folder / f"{mode}-clock.json").write_text(json.dumps(info, indent=2))
    finally:
        if pm.poll() is None:
            subprocess.run(
                [perf.PRESENTMON, "--terminate_existing_session", "--session_name", session],
                stdout=subprocess.DEVNULL,
                timeout=15,
                check=True,
            )
            pm.wait(timeout=15)


def replay(folder, addon):
    save = Path(__file__).resolve().parents[2] / "build/test_saves/ch12_bronco_river.sav"
    if not save.is_file() or not Path(perf.PRESENTMON).is_file() or not addon.is_file():
        raise ValueError("Need the river save, PresentMon and a test add-on")
    settings = cabin_sweep.lighting_settings("rt")
    settings.update(
        {
            "FrameLimit/DynamicFG": "0",
            "FrameLimit/Limit": "0",
            "FrameLimit/Enabled": "1",
            "LogSeconds": "10",
            "CaptureKey": "220",
            "CaptureSequence": "none:1:1",
            "DumpFolder": str(folder),
        }
    )

    def record(started):
        time.sleep(10)
        water_motion.turn(-10, 70)
        time.sleep(4)
        drive.still(folder, "view")
        for mode in ("rt", "pt"):
            record_mode(started, folder, mode)
        return game.game_in_front()

    if not check_place.replay(folder, save, record, settings, addon=addon):
        raise RuntimeError("Incomplete water run. Check ReShade.log and save restoration")


def bounds(log, mode, info):
    start, end = info["start"], info["end"]
    duration = (end["qpc"] - start["qpc"]) / start["frequency"]
    if duration <= 0 or abs(cabin_sweep.elapsed(end["seconds"], start["seconds"]) - duration) > 0.1:
        raise ValueError("clock changed during recording")
    if info["sequence"] != sequence(mode):
        raise ValueError("unexpected water sequence")
    names = [step.split(":")[0] for step in info["sequence"].split(";")]
    stamps = []
    for line in log.splitlines():
        match = re.search(r"Frame capture step (\d+)/16: (\w+) \(1 frames, settle 610\)", line)
        if not match and "Capture done: 16 frames (16 steps)" not in line:
            continue
        t = cabin_sweep.elapsed(film.seconds_of(line[:12]), start["seconds"])
        if not 0 <= t <= duration:
            continue
        if match:
            if len(stamps) >= 16 or int(match[1]) != len(stamps) + 1 or match[2] != names[len(stamps)]:
                raise ValueError("unexpected step order")
        elif len(stamps) != 16:
            raise ValueError("incomplete capture")
        stamps.append(t)
    if len(stamps) != 17 or min(np.diff(stamps)) < 2.5:
        raise ValueError("missing or short water timing window")
    return list(zip(names, stamps[:-1], stamps[1:], strict=True))


def effects(values):
    """Rows are blocks. Columns are neither, fade, cache and both (ms per present)."""
    a, b, c, d = values.T
    return {
        "fade": ((b - a) + (d - c)) / 2,
        "cache": ((c - a) + (d - b)) / 2,
        "both vs neither": d - a,
        "interaction": (d - c) - (b - a),
    }


def validate_passes(log, mode, start, steps):
    """Require actual water draws and the expected integrator inside the timed run."""
    if "2 shown frames per rendered frame (counted)." not in log or "with Dynamic FG" in log:
        raise ValueError("expected fixed 2x generation")
    lighting = water = 0
    for line in log.splitlines():
        if "Ambient light ours (" not in line and "Water reflections: draws" not in line:
            continue
        t = cabin_sweep.elapsed(film.seconds_of(line[:12]), start["seconds"])
        if not steps[0][1] + 10 < t < steps[-1][2]:
            continue
        if "Ambient light ours (" in line:
            if ("Ambient light ours (PathIndirect" in line) != (mode == "pt"):
                raise ValueError("lighting profile changed during timing")
            lighting += 1
        else:
            hit = re.search(r"Water reflections: draws (\d+), passes (\d+), skipped (\d+)", line)
            if not hit or hit[1] != hit[2] or int(hit[1]) == 0 or int(hit[3]):
                raise ValueError("water draws missing or skipped")
            water += 1
    if min(lighting, water) < 2:
        raise ValueError("insufficient lighting telemetry")


def report(folder, mode):
    info = json.loads((folder / f"{mode}-clock.json").read_text())
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    steps = bounds(log, mode, info)
    clock = info["start"]
    validate_passes(log, mode, clock, steps)
    at, ms, gpu, _ = bench_lighting.checked_presents(
        folder / f"{mode}.csv", clock["qpc"], clock["frequency"], steps[0][1], steps[-1][2]
    )
    values = np.zeros((4, 4))
    print(mode, "step, count, mean present, p99, GPU busy (ms)")
    for name, first, last in steps:
        keep = (at >= first + 1.6) & (at < last - 0.1)
        if keep.sum() < 100:
            raise ValueError(f"{name}: insufficient samples")
        mean = ms[keep].mean()
        values[int(name[2]), "abcd".index(name[3])] = mean
        print(f"{name} {keep.sum()} {mean:.4f} {np.percentile(ms[keep], 99):.3f} {gpu[keep].mean():.3f}")
    print("block means by cell", np.round(values.mean(axis=0), 4))
    print("range across repeats", np.round(np.ptp(values, axis=0), 4))
    for label, change in effects(values).items():
        print(f"{label}: {change.mean():+.4f} ms, blocks {np.round(change, 4)}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument(
        "--replay", type=Path, metavar="ADDON", help="run a new Steam session with this temporary build"
    )
    args = parser.parse_args()
    if args.replay:
        replay(args.folder.resolve(), args.replay.resolve())
    for profile in ("rt", "pt"):
        report(args.folder, profile)
