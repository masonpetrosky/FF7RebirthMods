"""The log's 5 s windows in time order, one line each: our GPU time and its main parts, and the lamps line (drawn, kept,
marked, gone, dropped; the grid). For a walk or anything else that changes over time without a capture sequence
(session 80: the short walk at The Hold's bar, `captures/session80/timeline.txt`); `step_costs.py` matches windows to a
capture sequence's steps instead.

    log_timeline.py [LOG] [--from HH:MM:SS]   (default: the game's ReShade.log, every window)
"""
import re
import sys

args = [a for a in sys.argv[1:]]
start = ""
if "--from" in args:
    i = args.index("--from")
    start = args[i + 1]
    del args[i:i + 2]
LOG = args[0] if args else (
    r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ReShade.log")

for line in open(LOG, encoding="utf-8", errors="replace"):
    t = line[:12]
    if t[:8] < start:
        continue
    if "GPU time of our work" in line:
        f = {}
        for key, pat in (("total", r"our work: ([\d.]+) ms"), ("local", r"local shadows ([\d.]+)"),
                         ("pixels", r"at the pixels ([\d.]+)"), ("extra", r"detail pixels' own ([\d.]+)"),
                         ("floor", r"floor's update ([\d.]+)"), ("cache", r"bounce cache's ([\d.]+)"),
                         ("refl", r"our reflections' ([\d.]+)")):
            m = re.search(pat, line)
            f[key] = m.group(1) if m else "-"
        print(t, "GPU", " ".join(f"{k} {v}" for k, v in f.items()))
    elif "Lamps (at the probes' hits)" in line:
        m = re.search(r"at most (\d+) drawn and (\d+) kept, (\d+) of them marked, (\d+) gone still given; "
                      r"(?:at most (\d+) fading in and (\d+) fading out; )?"
                      r"dropped in view (\d+), beyond the reach (\d+), after \d+ s (\d+)", line)
        g = re.search(r"Their grid: at most (\d+) entries, (\d+) lamps in a cell \((\d+) live\), cells up to (\d+) cm; "
                      r"coarsened to fit at (\d+) updates, none at (\d+)", line)
        if m:
            print(t, "LAMPS drawn %s kept %s marked %s gone %s fading in/out %s/%s dropped view/reach/old %s/%s/%s"
                  % tuple("-" if v is None else v for v in m.groups()),
                  "| grid entries %s most %s (%s live) cell %s coarsened %s none %s" % g.groups() if g else "")
    elif "Device:" in line and "lamps in" in line:
        m = re.search(r"the lamps in (\w+) memory", line)
        print(t, "DEVICE the lamps in", m.group(1) if m else "?", "memory")
