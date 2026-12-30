"""Cross-check InspectMeshViews=5 on the Costa street route against the base pass dump."""

import argparse
import math
import re
from collections import defaultdict
from itertools import groupby
from pathlib import Path

import numpy as np
from foliage_offsets import dispatch

VIEWS = re.compile(r"Wind views a5196a80fd778f3e at present (\d+) element (\d+) stable (\d+)")
PROBE = re.compile(r"Wind probe at present (\d+) indexed (\d+) sampled (\d+) invalid (\d+) max milli-cm (\d+)")
CAMERA = re.compile(r"Camera at (-?\d+ -?\d+ -?\d+, heading -?[\d.]+, pitch -?\d+\.\d+)")


def holds(log):
    """Log windows carry the last rounded camera, so discard the first window after a change."""
    windows = []
    for line in log.splitlines():
        if match := CAMERA.search(line):
            windows.append((match[1], []))
        if windows and (match := PROBE.search(line)):
            windows[-1][1].append((int(match[3]), int(match[5])))
    for camera, run in groupby(windows, key=lambda pair: pair[0]):
        settled = list(run)[1:]
        if len(settled) < 2:
            continue
        samples = [row for _, rows in settled for row in rows]
        if not samples:
            print(f"{camera}, {len(settled)} windows without probe reports")
            continue
        counts, peaks = zip(*samples, strict=True)
        print(
            f"{camera}, {len(settled)} windows, {len(samples)} rows, {min(counts)} to {max(counts)} sampled, "
            f"{len(set(peaks))} peaks from {min(peaks) / 1000:.3f} to {max(peaks) / 1000:.3f} cm"
        )


def peak_limit(folder):
    _, read, uints, *_ = dispatch(folder)
    info = uints("PrimitiveInfosSRVs", 2, 36)[3]
    start, size, frames, stride = map(int, info[[4, 5, 12, 13]])
    if (start, size, frames, stride) != (4454208, 548736, 12, 2858):
        raise ValueError("expected the Costa base pass palm animation")
    data = np.frombuffer(read("DeformContextASRVs", 2), "<f2", offset=start, count=size // 2)
    xyz = data.reshape(frames, stride, 8)[:, :, :3].astype(np.float64)
    # Linear interpolation and a saturated fade cannot increase the largest sample norm.
    return math.ceil(1000 * np.linalg.norm(xyz, axis=2).max()) + 1


def check(log, limit):
    views = VIEWS.findall(log)
    if not views or any(int(stable) != 7 for _, _, stable in views):
        raise ValueError("missing or unstable palm descriptors")
    peaks = defaultdict(set)
    presents = set()
    rows = 0
    for match in PROBE.finditer(log):
        frame, indexed, sampled, invalid, peak = map(int, match.groups())
        rows += 1
        if invalid or indexed != sampled or peak > limit or (not sampled and peak):
            raise ValueError(f"inconsistent or out-of-range result at present {frame}, {match.group()}")
        if sampled:
            peaks[sampled].add(peak)
            presents.add(frame)
    if not peaks:
        raise ValueError("no active samples on the route")
    count = max(peaks, key=lambda n: len(peaks[n]))
    high = max(max(values) for values in peaks.values())
    print(f"{len(views)} stable view reports, {rows} probe rows, {len(presents)} active presents")
    print(f"Peak {high / 1000:.3f} cm, bound {limit / 1000:.3f} cm")
    print(f"{len(peaks[count])} distinct peaks at {count} references")
    if len(presents) < 2 or len(peaks[count]) < 2:
        raise ValueError("no variation demonstrated at a repeated reference count")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="base pass event 12588")
    parser.add_argument("log", type=Path, help="ReShade.log for one mode 5 run")
    parser.add_argument("--holds", action="store_true", help="summarize repeated logged camera positions")
    args = parser.parse_args()
    text = args.log.read_text(encoding="utf-8-sig", errors="replace")
    check(text, peak_limit(args.folder))
    if args.holds:
        holds(text)
