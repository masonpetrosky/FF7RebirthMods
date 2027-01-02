"""Measure rendered frames and observed screen changes over the same interval.

One PresentMon --qpc_time trace and a ReShade log with lighting enabled.
The anchor JSON records tick, freq, wall (local seconds since midnight at
tick) and seconds (trace length). FrameLimit/LogStats provides a cross-check.
"""

import argparse
import bisect
import csv
import itertools
import json
import math
import re
from pathlib import Path

RENDER = re.compile(r"Ray Tracing: (\d+) frames in ([\d.]+) s\. Per frame:")
RATIO = re.compile(r"Shown ([\d.]+) fps, rendered ([\d.]+) fps, (\d+) per rendered frame \((\w+)\)")
CLOCK = re.compile(r"^(\d\d):(\d\d):(\d\d):(\d\d\d) ")


def interval(log, wall, seconds, offsets):
    """Use whole frame counter intervals with both ends inside the recording."""
    reports, stats = [], []
    for line in log.splitlines():
        count = RENDER.search(line)
        ratio = RATIO.search(line)
        if not (count or ratio):
            continue
        stamp = CLOCK.match(line)
        if not stamp:
            raise ValueError("Missing clock on a frame counter")
        h, m, s, ms = map(int, stamp.groups())
        t = (3600 * h + 60 * m + s + ms / 1000 - wall + 43200) % 86400 - 43200
        if 3 <= t <= seconds - 3:
            if count:
                reports.append((t, int(count[1]), float(count[2])))
            if ratio and ratio[4] == "counted":
                stats.append((t, float(ratio[1]), float(ratio[2]), int(ratio[3])))
    if len(reports) < 3 or reports[-1][0] - reports[0][0] < (seconds - 6) * 0.9:
        raise ValueError("Incomplete frame counter coverage")
    for (last, _, _), (end, n, duration) in itertools.pairwise(reports):
        if n <= 0 or end <= last or abs(end - last - duration) > 0.15:
            raise ValueError("Discontinuous frame counters")
        # PresentMon can bridge missing ETW events with one long interval.
        # Its durations still sum to the window length. Cross-check source
        # progress before treating that interval as a stall.
        if bisect.bisect_left(offsets, last) == bisect.bisect_left(offsets, end):
            raise ValueError("No presents during a complete interval of rendered frames")
    first, last = reports[0][0], reports[-1][0]
    return first, last, sum(n for _, n, _ in reports[1:]), [s for s in stats if first <= s[0] < last]


def measure(log, rows, *, tick, freq, wall, seconds):
    """Count each frame at its display event, allowing for queued presents at either end."""
    if not (freq > 0 and 0 <= wall < 86400 and 10 < seconds < 43200):
        raise ValueError("Invalid recording clock")
    if not rows or len({(r["ProcessID"], r["SwapChainAddress"]) for r in rows}) != 1:
        raise ValueError("Expected one game swap chain")
    offsets = [(int(row["TimeInQPC"]) - tick) / freq for row in rows]
    if any(a >= b for a, b in itertools.pairwise(offsets)):
        raise ValueError("Unordered timing")
    first, last, rendered, stats = interval(log, wall, seconds, offsets)
    if offsets[0] > first or offsets[-1] < last:
        raise ValueError("Incomplete timing")
    modes, tearing, present, displayed = set(), set(), 0, []
    for t, row in zip(offsets, rows):
        if first <= t < last:
            modes.add(row["PresentMode"])
            tearing.add(row["AllowsTearing"])
            present += 1
        change = row["MsBetweenDisplayChange"]
        if change in ("", "NA") or float(change) == 0:
            continue
        lag = float(row["MsUntilDisplayed"])
        if not (math.isfinite(lag) and lag >= 0 and math.isfinite(float(change)) and float(change) > 0):
            raise ValueError("Invalid display event")
        if first <= t + lag / 1000 < last:
            displayed.append(float(change))
    elapsed = last - first
    if not displayed or abs(sum(displayed) / 1000 - elapsed) > max(0.1, elapsed * 0.01):
        raise ValueError("Screen changes do not span the measurement")
    count = len(displayed)
    displayed.sort()
    result = dict(seconds=round(elapsed, 3), rendered=rendered, display_changes=count, presents=present,
                  rendered_fps=round(rendered / elapsed, 2), displayed_fps=round(count / elapsed, 2),
                  presents_fps=round(present / elapsed, 2), changes_per_render=round(count / rendered, 3),
                  display_p99_ms=round(displayed[math.ceil(count * 0.99) - 1], 3),
                  longest_display_ms=round(displayed[-1], 3), display_over_50=sum(x > 50 for x in displayed),
                  modes=sorted(modes), tearing_allowed=sorted(tearing), counted_samples=len(stats))
    if stats:
        result["sampled_ratios"] = sorted({row[3] for row in stats})
        result["sampled_changes"] = sum(a[3] != b[3] for a, b in itertools.pairwise(stats))
    return result


def read_trace(log_path, csv_path, anchor):
    with csv_path.open(encoding="utf-8-sig", newline="") as stream:
        rows = list(csv.DictReader(stream))
    return measure(log_path.read_text(encoding="utf-8-sig"), rows,
                   **{key: anchor[key] for key in ("tick", "freq", "wall", "seconds")})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("log", "csv", "anchor"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    print(json.dumps(read_trace(args.log, args.csv, json.loads(args.anchor.read_text(encoding="utf-8"))), indent=2))
