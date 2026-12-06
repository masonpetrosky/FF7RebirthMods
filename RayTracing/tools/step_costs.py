"""The log's 5 s GPU time windows matched to the last capture sequence's steps: what each step's state costs.

    step_costs.py [LOG] [--presentmon CSV] [--settle S]   (default LOG: the game's ReShade.log)

A sequence for costs holds each state long enough for whole windows: 1500 presents (about 33 s at the bar's 45 a
second) gives several a step, e.g. session 79's Tier 2 A/B/A/B (tier12:1:1500:local_unsh=1; tier1:1:1500:...).

A window counts for a step when it lies wholly inside the step (from the step's start line to the next step's or the
end). Prints per window: the step, local shadows, the ambient light's parts, the pixel pass and its two parts, the
total, and the whole frame's time a present (`frame`, the window's wall clock over its presents: the game's work and
ours; build 55 on); then per step the means, with the frame's as frames a second.

--presentmon: PresentMon's CSV recorded over the sequence (`--qpc_time`; session 88's
`../FF7RebirthMods/captures/perf/2026-12-05-session88`): per step, its presents after the first --settle seconds
(default 4), the frame, GPU busy and CPU busy means. Its times are QueryPerformanceCounter's, matched to the log's
clock through this PC's counter now: read it on the day of the recording, before a restart.
"""
import argparse
import csv
import ctypes
import datetime
import re
import sys
import time

parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("log", nargs="?", default=(
    r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ReShade.log"))
parser.add_argument("--presentmon")
parser.add_argument("--settle", type=float, default=4.0)
args = parser.parse_args()


def stamp(line):
    m = re.match(r"(\d\d):(\d\d):(\d\d):(\d\d\d)", line)
    if not m:
        return None
    h, mi, s, ms = map(int, m.groups())
    return ((h * 60 + mi) * 60 + s) + ms / 1000.0


steps = []  # (time, name)
windows = []  # (time, dict)
end = None
frame = float("nan")  # the window's "The frame:" line, logged just before its GPU time line
for line in open(args.log, encoding="utf-8", errors="replace"):
    t = stamp(line)
    if t is None:
        continue
    m = re.search(r"Frame capture step (\d+)/\d+: (\S+) \(", line)
    if m:
        if m.group(1) == "1":  # a new run: only the last one counts
            steps, end = [], None
        steps.append((t, m.group(2)))
    if "Capture done" in line or "Frame capture cancelled" in line:
        end = t
    m = re.search(r"The frame: ([\d.]+) ms a present", line)
    if m:
        frame = float(m.group(1))
    if "GPU time of our work" in line:
        g = {}
        for key, pat in (("total", r"our work: ([\d.]+) ms"), ("local", r"local shadows ([\d.]+)"),
                         ("ambient", r"our ambient light's ([\d.]+)"), ("rays", r"rays ([\d.]+), reuse"),
                         ("blend", r"blend ([\d.]+)"), ("pixels", r"at the pixels ([\d.]+)"),
                         ("extra", r"detail pixels' own ([\d.]+)"), ("floor", r"floor's update ([\d.]+)"),
                         ("cache", r"bounce cache's ([\d.]+)"),
                         ("chars", r"characters and props ([\d.]+)"), ("refl", r"our reflections' ([\d.]+)")):
            mm = re.search(pat, line)
            g[key] = float(mm.group(1)) if mm else float("nan")
        g["frame"], frame = frame, float("nan")
        windows.append((t, g))
if not steps:
    sys.exit("no capture steps in the log")
bounds = [(steps[i][0], steps[i + 1][0] if i + 1 < len(steps) else (end or 1e9), steps[i][1]) for i in range(len(steps))]
per = {}
keys = ("local", "ambient", "rays", "blend", "pixels", "extra", "floor", "cache", "chars", "refl", "total", "frame")
print("window end  step           " + " ".join(f"{k:>7}" for k in keys))
for t, g in windows:
    for a, b, name in bounds:
        if a <= t - 5.0 and t <= b:
            per.setdefault(name, []).append(g)
            print(f"{t:10.1f}  {name:14s} " + " ".join(f"{g[k]:7.3f}" for k in keys))
print("means:")
for a, b, name in bounds:
    w = per.get(name, [])
    if w:
        frame_ms = sum(x["frame"] for x in w) / len(w)
        print(f"  {name:14s} ({len(w)}) " + " ".join(f"{k} {sum(x[k] for x in w) / len(w):.3f}" for k in keys) +
              f" ({1000.0 / frame_ms:.1f} a second)")
    else:
        print(f"  {name:14s} no whole window ({b - a:.1f} s)")

if args.presentmon:
    freq, count = ctypes.c_int64(), ctypes.c_int64()
    ctypes.windll.kernel32.QueryPerformanceFrequency(ctypes.byref(freq))
    ctypes.windll.kernel32.QueryPerformanceCounter(ctypes.byref(count))
    midnight = datetime.datetime.combine(datetime.date.today(), datetime.time()).timestamp()
    offset = time.time() - midnight - count.value / freq.value  # the log's seconds of the day at the counter's 0
    rows = []
    with open(args.presentmon, encoding="utf-8-sig") as f:
        for r in csv.DictReader(f):
            try:
                rows.append((int(r["TimeInQPC"]) / freq.value + offset, float(r["MsBetweenPresents"]),
                             float(r["MsGPUBusy"]), float(r["MsCPUBusy"]), r["PresentMode"]))
            except (ValueError, KeyError):
                pass
    print(f"PresentMon: {len(rows)} presents, {sorted(set(r[4] for r in rows))}; per step after its first "
          f"{args.settle:g} s:")
    for a, b, name in bounds:
        sel = [r for r in rows if a + args.settle <= r[0] < b]
        if not sel:
            print(f"  {name:20s} no presents (another day's recording, or a restart since)")
            continue
        n = len(sel)
        fr = sum(r[1] for r in sel) / n
        print(f"  {name:20s} ({n:5d}) frame {fr:7.3f} ms ({1000 / fr:5.1f} a second), GPU busy "
              f"{sum(r[2] for r in sel) / n:7.3f}, CPU busy {sum(r[3] for r in sel) / n:7.3f}")
