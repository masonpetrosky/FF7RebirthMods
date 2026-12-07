"""The glossy parts' own motion through a session's takes: ReShade.log's GlossyMotionLog lines (each 8 frames late, about
0.125 s at 64 a second: shifted back by that) against each take's times in orbit.json (the held key's start and end).
Per take and state, in windows of --step seconds from the key's start: the lines' median p50 and p90, their largest
p90, the share of pixels from 1.5 px (median) and the held form's mean.
glossy_motion.py SESSION_DIR TAKE [TAKE...] [--log PATH] [--step S] [--after S]"""
import argparse
import json
import os
import re
import statistics

LOG = ("C:/Program Files (x86)/Steam/steamapps/common/FINAL FANTASY VII REBIRTH/End/Binaries/Win64/ReShade.log")
parser = argparse.ArgumentParser()
parser.add_argument("session")
parser.add_argument("takes", nargs="+")
parser.add_argument("--log", default=LOG)
parser.add_argument("--step", type=float, default=0.25)
parser.add_argument("--after", type=float, default=3.0, help="seconds after the key's end")
parser.add_argument("--late", type=float, default=0.125, help="the lines' lateness, seconds")
args = parser.parse_args()


def seconds(t):
    h, m, s, ms = (int(x) for x in t.split(":"))
    return h * 3600 + m * 60 + s + ms / 1000


pat = re.compile(r"^(\d\d:\d\d:\d\d:\d\d\d) .*Glossy motion, frame \d+: (\d+) pixels \((\d+) without the last view\); "
                 r"own motion p10 (\S+), p50 (\S+), p90 (\S+), p99 (\S+), max (\S+) px; ([\d.]+)% from 1.5 px, "
                 r"([\d.]+)% from 3; held form ([\d.]+) on average, ([\d.]+)% at 0.5 or more.")


def num(x):
    return float(x.rstrip("+")) if x != "-" else 0.0


lines = []
for line in open(args.log, encoding="utf-8", errors="replace"):
    m = pat.search(line)
    if m:
        lines.append((seconds(m.group(1)) - args.late, int(m.group(2)), num(m.group(5)), num(m.group(6)),
                      float(m.group(9)), float(m.group(11))))
print(f"{len(lines)} motion lines in the log")
for take in args.takes:
    report = json.load(open(os.path.join(args.session, take, "orbit.json")))
    for state, entry in report["states"].items():
        t = entry.get("times")
        if not t or "start" not in t:
            continue
        t0, t1 = seconds(t["start"]), seconds(t["end"])
        print(f"{take} {state}: key {t['start']}-{t['end']} ({t1 - t0:.2f} s)")
        k = t0 - 0.5
        while k < t1 + args.after:
            w = [l for l in lines if k <= l[0] < k + args.step and l[1] > 0]
            tag = "run " if t0 <= k < t1 else "     "
            if w:
                print(f"  {tag}{k - t1:+5.2f} s from the stop: {len(w):2d} lines, {statistics.median(l[1] for l in w):6.0f} px; "
                      f"own p50 {statistics.median(l[2] for l in w):.2f} p90 {statistics.median(l[3] for l in w):.2f} "
                      f"(largest {max(l[3] for l in w):.2f}); from 1.5 px {statistics.median(l[4] for l in w):5.1f}%; "
                      f"held {statistics.mean(l[5] for l in w):.2f}")
            else:
                print(f"  {tag}{k - t1:+5.2f} s from the stop: no lines")
            k += args.step
