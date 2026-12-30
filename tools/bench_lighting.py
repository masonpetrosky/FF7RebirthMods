"""Measure the unfilmed Chapter 12 flight in one lighting mode. Use the shared analysis Python.

Run arms in alternating order, at least three times each. The game, RR and other mod settings
stay as installed. The game arm keeps RR but disables lighting and geometry capture. Matching
camera cuts bound the same segment in every run. No film, screenshots or blanket ETW stop.

--ini gives the run settings of its own (put back at its end). --hold keeps so much video memory from the game while it
runs, in MiB (RayTracing/tests/vram_hog.cpp): on a 16 GB card 4096 leaves what one of 12 GB has. Its scene memory
goes by the real card, so give that card's too: --ini SoupMB=384 BlasMB=512 (RayTracing/src/capture/capture_manager.hpp).
"""

import argparse
import contextlib
import csv
import hashlib
import json
import os
import subprocess
from collections import Counter
from datetime import datetime
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import cabin_sweep
import check_cabin
import check_lighting_session
import check_place
import film
import game
import numpy as np
import perf_session as perf

DURATION = 148


def clock():
    before = perf.qpc()
    now = datetime.now()
    after = perf.qpc()
    return {
        "qpc": (before + after) // 2,
        "frequency": perf.qpc_frequency(),
        "seconds": now.hour * 3600 + now.minute * 60 + now.second + now.microsecond * 1e-6,
    }


def measure(csv_path, settings, log):
    anchor = check_cabin.find_shot(log, check_cabin.FIRST_SHOT)
    if not anchor:
        raise ValueError("Missing the cabin lead-in")
    number, zero = anchor
    starts = [
        cabin_sweep.elapsed(film.seconds_of(line[:12]), zero) for line in log.splitlines() if check_cabin.CUT in line
    ]
    cuts = dict(enumerate(starts, 15 - number))
    if 6 not in cuts or 27 not in cuts:
        raise ValueError("Missing opening or river cuts")
    first, last = cuts[6] + 10, cuts[27] + 8
    if not 82 < last - first < 102:
        raise ValueError(f"Unexpected flight duration {last - first:.1f} s")
    clock0, clock1 = settings["start"], settings["end"]
    span = (clock1["qpc"] - clock0["qpc"]) / clock0["frequency"]
    if abs(cabin_sweep.elapsed(clock1["seconds"], clock0["seconds"]) - span) > 0.1:
        raise ValueError("Clock changed during the run")
    origin = cabin_sweep.elapsed(clock0["seconds"], zero)
    at, ms, gpu, sample = checked_presents(csv_path, clock0["qpc"], clock0["frequency"], first, last, origin)
    return {
        "profile": settings["mode"] + ("-quality" if settings["quality"] else ""),
        "frames": len(ms),
        "seconds": round(last - first, 3),
        "fps": round(1000 / np.mean(ms), 2),
        "present_mode": sample[0]["PresentMode"],
        "gpu_busy_median_ms": round(float(np.median(gpu)), 2),
        "median_ms": round(float(np.median(ms)), 2),
        "p95_ms": round(float(np.percentile(ms, 95)), 2),
        "p99_ms": round(float(np.percentile(ms, 99)), 2),
        "peak_ms": round(float(ms.max()), 2),
        "over_50_ms": int(np.count_nonzero(ms > 50)),
        "peak_gpu_busy_ms": round(float(gpu[np.argmax(ms)]), 2),
        "peak_from_cabin": round(float(at[np.argmax(ms)]), 3),
    }


def checked_presents(csv_path, tick0, frequency, first, last, origin=0.0):
    """One complete interval of independent flips. The clock at tick0 reads origin seconds."""
    if not (frequency > 0 and np.isfinite([first, last, origin]).all() and first < last):
        raise ValueError("Invalid timing window")
    with csv_path.open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        raise ValueError("PresentMon recorded no presents. Check the monitor")
    if len({r["SwapChainAddress"] for r in rows}) != 1:
        raise ValueError("Expected a single swap chain")
    tick = np.array([int(r["TimeInQPC"]) for r in rows], np.int64)
    offsets = (tick - tick0) / frequency + origin
    if offsets[0] > first or offsets[-1] < last or np.any(np.diff(tick) <= 0):
        raise ValueError("Incomplete timing or invalid present order")
    begin, end = offsets.searchsorted([first, last])
    sample = rows[begin:end]
    if not sample:
        raise ValueError("No presents in the measured interval")
    ms = np.array([float(r["MsBetweenPresents"]) for r in sample])
    # Include the interval crossing the start boundary when there is a preceding present.
    elapsed = np.diff(tick[max(0, begin - 1) : end]) * 1000 / frequency
    measured = ms if begin else ms[1:]
    if np.any(np.abs(measured - elapsed) > 0.02):
        raise ValueError("A present is missing from the QPC timeline")
    # Both kinds of independent flip go straight to the display. Now and then Windows takes the other one for a moment
    # (37 to 169 ms in four flights of 2026-12-27, no frame of them slower than those round them): a quarter second.
    modes = Counter()
    for row, took in zip(sample, ms, strict=True):
        modes[row["PresentMode"]] += took
    direct = {"Hardware: Independent Flip", "Hardware Composed: Independent Flip"}
    if not modes.keys() <= direct or modes.total() - max(modes.values()) > 250:
        raise ValueError(f"Presentation mode changed or lost independent flip {dict(modes)}")
    gpu = np.array([float(r["MsGPUBusy"]) for r in sample])
    if not np.all(np.isfinite(gpu) & (gpu > 0)):
        raise ValueError("Missing GPU activity in the measured segment")
    if not np.all(np.isfinite(ms) & (ms > 0)) or abs(ms.sum() / 1000 - (last - first)) > 0.2:
        raise ValueError("Missing or invalid present intervals")
    return offsets[begin:end], ms, gpu, sample


@contextlib.contextmanager
def held(mib):
    """So much video memory kept from the game."""
    if not mib:
        yield
        return
    hog = subprocess.Popen(
        [check_cabin.ROOT / "RayTracing/build/vram_hog.exe", str(mib), "900"], stdout=subprocess.DEVNULL
    )
    try:
        yield
        if hog.poll() is not None:
            raise RuntimeError("The video memory was not held to the end")
    finally:
        hog.kill()
        hog.wait(10)


def replay(folder, mode, quality, ini=(), hold=0):
    save = check_cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not save.is_file() or not Path(perf.PRESENTMON).is_file():
        raise ValueError("Need the Chapter 12 test save and PresentMon")
    changes = cabin_sweep.lighting_settings(mode, quality)
    changes.update(CaptureKey="0", DumpFolder="", CaptureSequence="", LogSeconds="10")
    changes.update(dict(pair.split("=", 1) for pair in ini))
    addon = Path(perf.GAME_DIR) / "FF7RebirthMods.addon64"
    digest = hashlib.sha256(addon.read_bytes()).hexdigest()
    settings = {"mode": mode, "quality": quality, "addon": digest, "ini": list(ini), "held_mib": hold}

    def record(started):
        initial = game.log_since(started)
        if ("; capture off," if mode == "game" else "; capture on,") not in initial:
            raise ValueError("Wrong geometry capture state")
        settings["start"] = clock()
        print(f"{game.now()} {mode}, {DURATION} seconds from here", flush=True)
        subprocess.run(
            [
                perf.PRESENTMON,
                "--process_name",
                perf.GAME,
                "--output_file",
                str(folder / "timing.csv"),
                "--qpc_time",
                "--no_console_stats",
                "--session_name",
                f"FF7Lighting-{os.getpid()}",
                "--timed",
                str(DURATION),
                "--terminate_after_timed",
            ],
            stdout=subprocess.DEVNULL,
            check=True,
            timeout=DURATION + 15,
        )
        settings["end"] = clock()
        (folder / "timing.json").write_text(json.dumps(settings, indent=2))
        return game.game_in_front()

    with held(hold):
        done = check_place.replay(folder, save, record, changes)
    if not done:
        raise RuntimeError("Incomplete run. Check ReShade.log and save restoration")


def validate_profile(log, mode, quality):
    level = "Quality" if quality else "Performance"
    if mode == "game":
        expected = "game lighting"
    elif mode == "pt":
        expected = f"Path tracing, {level}"
    elif mode in ("rt", "default"):
        extra = level if mode == "rt" else "off"
        expected = f"Ray tracing, GI {extra}, reflections {extra}, shadows {level}, AO {level}"
    else:
        raise ValueError(f"Unknown mode {mode}")
    if f"; {expected},".lower() not in log.lower() or "Ray Tracing: Lighting: " in log:
        raise ValueError(f"Did not hold {expected}")
    if mode == "game":
        if "; capture off," not in log or check_place.CRASH in log or "| ERROR " in log:
            raise ValueError("Invalid control")
        _, marker, samples = log.partition(check_lighting_session.START)
        if not marker:
            raise ValueError("Control needs the same Ray Reconstruction setup")
        counts: Counter[str] = Counter()
        check_lighting_session.check_inputs(samples, counts)
        return counts
    return check_lighting_session.check_session(log, flight=True, mode=mode, quality=quality)


def report(folder):
    settings = json.loads((folder / "timing.json").read_text())
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    result = measure(folder / "timing.csv", settings, log)
    result["counts"] = dict(validate_profile(log, settings["mode"], settings["quality"]))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--replay", choices=["game", "default", "rt", "pt"], help="omit to recheck a saved run")
    parser.add_argument("--quality", action="store_true")
    parser.add_argument("--ini", action="extend", nargs="+", default=[], metavar="KEY=VALUE")
    parser.add_argument("--hold", type=int, default=0, metavar="MIB")
    args = parser.parse_args()
    if args.quality and (not args.replay or args.replay == "game"):
        parser.error("--quality requires a traced replay")
    if args.replay:
        replay(args.folder.resolve(), args.replay, args.quality, args.ini, args.hold)
    print(json.dumps(report(args.folder)))
