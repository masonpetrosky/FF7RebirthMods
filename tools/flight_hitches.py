"""Locate the same Chapter 12 frame spikes across independent starts of the flight.

Pass the route_session.py output directories (wait:45 or wait:90, --lead 0, immediately after
loading ch12_bronco_start.sav). Measured with the game's 120 fps limit and no lighting mod.
The run clock can slip by half a second. Locate a separate GPU burst and measure each window
relative to it, even if there is no longer a hitch in that window. See StreamingFix/docs/recon.md.
Check the save, settings and pictures separately. A timing file cannot identify the scene.
"""

import argparse
import csv
import json
import sys
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import bench_lighting
import compare_film
import numpy as np

ANCHOR = 22.26
WINDOWS = (5.93, 32.43, 32.75, 62.10, 84.77)
HALF_WIDTH = 0.09  # seconds, small enough to separate the cut from the allocator stall


def locate(at, ms, gpu, duration):
    # One frame with long GPU time among 6-10 ms frames in every control. Using the slowest frame instead
    # can pick an unrelated stall or the very spike the experiment hopes to remove.
    candidates = np.flatnonzero((np.abs(at - ANCHOR) < 1.0) & (gpu >= 17))
    if len(candidates) != 1:
        raise ValueError(f"expected one GPU burst near {ANCHOR} s, found {len(candidates)}")
    anchor = candidates[0]
    shift = at[anchor] - ANCHOR
    peaks = {}
    for t in WINDOWS:
        if t >= duration:
            continue
        inside = np.flatnonzero(np.abs(at - shift - t) <= HALF_WIDTH)
        if not len(inside):
            raise ValueError(f"no presents near {t} s")
        peaks[t] = inside[ms[inside].argmax()]
    return anchor, peaks


def read(folder):
    route = json.loads((folder / "route.json").read_text(encoding="utf-8"))
    steps = route["steps"]
    if route.get("film") or len(steps) != 1 or steps[0]["step"] not in ("wait:45", "wait:90"):
        raise ValueError("expected one unfilmed wait:45 or wait:90")
    duration = int(steps[0]["step"].split(":")[1])
    start, end = steps[0]["qpc"]
    frequency = route["qpc_frequency"]
    if frequency <= 0 or abs((end - start) / frequency - duration) > 0.25:
        raise ValueError("route length differs from requested wait")
    at, ms, gpu, _ = bench_lighting.checked_presents(folder / "presentmon.csv", start, frequency, 0.4, duration - 0.5)
    anchor, peaks = locate(at, ms, gpu, duration)
    mean, low = compare_film.rates(ms)
    lines = [
        f"{folder} ({len(ms)} frames, {mean:.2f} fps, slowest 1% {low:.2f} fps)",
        f"  GPU burst at {at[anchor]:.3f} s ({gpu[anchor]:.2f} ms busy), clock shift {at[anchor] - ANCHOR:+.3f} s",
        "  Aligned    Actual    Frame ms   GPU busy ms",
    ]
    for t, i in peaks.items():
        lines.append(f"  {t:5.2f} s   {at[i]:6.3f} s   {ms[i]:6.2f}      {gpu[i]:6.2f}")
    return "\n".join(lines)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    for folder in parser.parse_args().folders:
        try:
            print(read(folder))
        except (OSError, ValueError, KeyError, TypeError, IndexError, csv.Error) as error:
            sys.exit(f"{folder}: no comparison. {error}")
