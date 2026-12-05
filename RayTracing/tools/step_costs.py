"""The log's 5 s GPU time windows matched to the last capture sequence's steps: what each step's state costs.

    step_costs.py [LOG]   (default: the game's ReShade.log)

A sequence for costs holds each state long enough for whole windows: 1500 presents (about 11 s with frame
generation) gives two a step, e.g. session 79's Tier 2 A/B/A/B (tier12:1:1500:local_unsh=1; tier1:1:1500:...).

A window counts for a step when it lies wholly inside the step (from the step's start line to the next step's or the
end). Prints per window: the step, local shadows, the ambient light's parts, the pixel pass and its two parts, the
total; then per step the means.
"""
import re
import sys
from datetime import datetime

LOG = sys.argv[1] if len(sys.argv) > 1 else (
    r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ReShade.log")


def stamp(line):
    m = re.match(r"(\d\d):(\d\d):(\d\d):(\d\d\d)", line)
    if not m:
        return None
    h, mi, s, ms = map(int, m.groups())
    return ((h * 60 + mi) * 60 + s) + ms / 1000.0


steps = []  # (time, name)
windows = []  # (time, dict)
end = None
for line in open(LOG, encoding="utf-8", errors="replace"):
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
        windows.append((t, g))
if not steps:
    sys.exit("no capture steps in the log")
bounds = [(steps[i][0], steps[i + 1][0] if i + 1 < len(steps) else (end or 1e9), steps[i][1]) for i in range(len(steps))]
per = {}
keys = ("local", "ambient", "rays", "blend", "pixels", "extra", "floor", "cache", "chars", "refl", "total")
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
        print(f"  {name:14s} ({len(w)}) " + " ".join(f"{k} {sum(x[k] for x in w) / len(w):.3f}" for k in keys))
    else:
        print(f"  {name:14s} no whole window ({b - a:.1f} s)")
