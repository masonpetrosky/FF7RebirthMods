"""Compare high-frequency detail within Chapter 14 presentation bursts.

Use the private 4K HDR development capture described in RayTracing/docs/recon.md.
Positions describe QPC timing only. They cannot identify the source render.
"""

import argparse
import itertools
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
from measurements import shoreline
from measurements.moving_grain import CEILING, WALL

CROP = [1500, 600, 1930, 880]


def milliseconds(clock):
    h, m, s, ms = map(int, clock.split(":"))
    return ((h * 60 + m) * 60 + s) * 1000 + ms


def rr_cuts(log):
    """Camera cut timestamps in milliseconds, also available with indirect light disabled."""
    return [milliseconds(line[:12]) for line in log.splitlines() if "Ray Reconstruction: a camera cut;" in line]


def approaches(cuts):
    """Recognize the three shots leading up to the window, before the close-up arrives."""
    steps = (3630, 3270, 2680)
    for i in range(3, len(cuts)):
        gaps = [(cuts[k] - cuts[k - 1]) % 86400000 for k in range(i - 2, i + 1)]
        if all(abs(gap - expected) < 125 for gap, expected in zip(gaps, steps, strict=True)):
            yield i


def window_cut(log):
    """Independently verify the actual cut. Keep the two-spot cross-check where it is available."""
    cuts = rr_cuts(log)
    starts = list(approaches(cuts))
    if len(starts) != 1 or starts[0] + 1 >= len(cuts):
        raise ValueError("Expected a single helicopter approach and the next camera cut")
    start = starts[0]
    shot = cuts[start + 1]
    if not 9600 <= (shot - cuts[start]) % 86400000 <= 9900:
        raise ValueError("Wrong helicopter approach duration")
    if "A new shot:" in log and abs((shot - cut_time(log) + 43200000) % 86400000 - 43200000) > 30:
        raise ValueError("Camera and lamp cuts disagree")
    return shot


def cut_time(log):
    starts = [line for line in log.splitlines() if "A new shot:" in line]
    matches = [
        (milliseconds(first[:12]), milliseconds(second[:12]))
        for first, second in itertools.pairwise(starts)
        if "3 lamps drawn, 3 kept, 3 of" in first and "2 lamps drawn, 2 kept" in second
    ]
    if len(matches) != 1 or not 9600 <= (matches[0][1] - matches[0][0]) % 86400000 <= 9900:
        raise ValueError("Expected one helicopter approach ending at the two-spot close-up")
    return matches[0][1]


def bursts(qpc_ms, times, start, stop):
    """Group consecutive calls between long gaps in the 4K PT recordings."""
    if qpc_ms.shape != times.shape or not np.all(np.diff(qpc_ms) > 0):
        raise ValueError("Need timestamps for every present in order")
    indices = np.flatnonzero((times >= start) & (times < stop))
    if (
        len(indices) < 8
        or np.any(np.diff(indices) != 1)
        or np.any(np.diff(times[indices]) < 0)
        or np.diff([start, *times[indices], stop]).max() > 60
    ):
        raise ValueError("Missing panel coverage")
    starts = np.flatnonzero(np.diff(qpc_ms) > 12) + 1
    groups = {}
    for a, b in itertools.pairwise(starts):
        if a < indices[0] or b - 1 > indices[-1]:
            continue
        if not 2 <= b - a <= 6 or qpc_ms[b] - qpc_ms[a] > 60:
            raise ValueError("Unexpected cadence. Inspect the per-present timings")
        groups.setdefault(b - a, []).append(np.arange(a, b))
    if sum(map(len, groups.values())) < 4:
        raise ValueError("Need at least four complete bursts")
    return groups


def measure(frame, box):
    x, y, w, h = box
    x -= CROP[0]
    y -= CROP[1]
    patch = shoreline.water.brightness(frame[y - 5 : y + h + 5, x - 5 : x + w + 5])
    return np.abs(patch - cv2.blur(patch, (11, 11)))[5:-5, 5:-5].mean()


def source_matches(source, shown):
    """Require 99.99% identical RGB pixels and at most one code on the remainder."""
    if source.shape[1:] != shown.shape[1:] or source.dtype != np.uint32 or shown.dtype != np.uint32:
        raise ValueError("Need matching packed HDR10 crops")

    def same(a, b):
        changed = ((a ^ b) & 0x3FFFFFFF) != 0
        if np.count_nonzero(changed) > limit:
            return False
        left, right = a[changed].astype(int), b[changed].astype(int)
        return all(np.all(np.abs(((left >> k) & 1023) - ((right >> k) & 1023)) <= 1) for k in (0, 10, 20))

    limit = source.shape[1] * source.shape[2] // 10000
    samples = source[:, ::16, ::16]
    matches = np.full(len(shown), -1)
    for i, frame in enumerate(shown):
        changes = np.count_nonzero((samples ^ frame[::16, ::16]) & 0x3FFFFFFF, axis=(1, 2))
        valid = [j for j in np.flatnonzero(changes <= limit) if same(frame, source[j])]
        if len(valid) == 1:
            matches[i] = valid[0]
    return matches


def source_positions(matches, groups):
    indices = matches[np.array(groups)]
    found = indices >= 0
    if np.any(found.sum(axis=1) != 1) or np.any(np.diff(indices[found]) != 1):
        raise ValueError("Expected one distinct consecutive source per burst")
    return found.argmax(axis=1)


def report(folder):
    log = (folder / "ReShade.log").read_text(encoding="utf-8", errors="replace")
    cut = cut_time(log) if "A new shot:" in log else window_cut(log)
    frames = shoreline.load_frames(folder, "window", CROP, 1, 520)
    matches = None
    path = folder / "source.bin"
    if path.exists():
        # Private readback has a completion flag, count and 120 QPC timestamps.
        # Each 430-pixel row occupies 448 pixels at D3D12 copy alignment.
        if path.stat().st_size != 968 + 120 * 280 * 1792 or list(np.fromfile(path, "<i4", count=2)) != [2, 120]:
            raise ValueError("Incomplete HUDLessColor readback")
        source = np.memmap(path, dtype="<u4", mode="r", offset=968, shape=(120, 280, 448))
        matches = source_matches(source[:, :, :430], frames)
    meta, _, _, clocks = shoreline.water.film.load(folder, "window")
    qpc_ms = np.array([q for q, _ in clocks]) * (1000 / meta["qpc_frequency"])
    times = np.array([-((cut - milliseconds(clock)) % 86400000) for _, clock in clocks])
    for label, box, start, stop in (("ceiling", CEILING, -2940, -2500), ("wall", WALL, -2390, -2140)):
        for rate, groups in bursts(qpc_ms, times, start, stop).items():
            detail = np.array([[measure(frames[i], box) for i in group] for group in groups])
            print(f"{label} {len(groups)} bursts of {rate}, median absolute detail by position in stops")
            print(" ".join(f"{d:.4f}" for d in np.median(detail, axis=0)))
            print("peak counts", np.bincount(detail.argmax(axis=1), minlength=rate))
            if matches is not None:
                positions = source_positions(matches, groups)
                print("matched RGB source counts", np.bincount(positions, minlength=rate))
                print("median source detail", f"{np.median(detail[np.arange(len(groups)), positions]):.4f}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    report(args.folder)
