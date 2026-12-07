"""Every check dump in a folder (the add-on's DumpFolder): the shares of the samples where the game shows a surface,
how far the 'nearer' ones are nearer (a leaf card in front of the background far; a surface at another level of
detail only slightly), how they cluster (connected samples), and the game's median distance at them in metres.

check_stats.py FOLDER
"""
import glob
import os
import re
import sys

import numpy as np
from scipy import ndimage

folder = sys.argv[1]
files = sorted(glob.glob(os.path.join(folder, 'check_*.bin')), key=lambda p: int(m.group(1)) if (m := re.search(r'(\d+)', os.path.basename(p))) else 0)
print(f"{'file':>13} {'surface':>7} {'within':>6} {'farther':>7} {'nearer':>6} {'nohit':>6} | nearer by: {'1-5%':>5} {'5-30%':>5} {'>30%':>5} | clusters {'n':>4} {'largest':>7} | far(m) med")
for path in files:
    raw = open(path, 'rb').read()
    w, h = np.frombuffer(raw, np.uint32, 2)
    values = (len(raw) - 8) // (4 * int(w) * int(h))  # 2 before build 40 (ours, the game's), 3 since (what casts)
    d = np.frombuffer(raw, np.float32, int(w) * int(h) * values, 8).reshape(int(h), int(w), values)
    ours, game = d[..., 0], d[..., 1]
    surface = game > 0
    both = surface & (ours > 0)
    rel = np.zeros(ours.shape, np.float32)
    rel[both] = (ours[both] - game[both]) / game[both]
    within = both & (np.abs(rel) <= 0.01)
    farther = both & (rel > 0.01)
    nearer = both & (rel < -0.01)
    nohit = surface & (ours <= 0)
    n = surface.sum()
    def pct(m, n=n):
        return 100.0 * m.sum() / max(n, 1)
    near_small = nearer & (rel >= -0.05)
    near_mid = nearer & (rel < -0.05) & (rel >= -0.3)
    near_big = nearer & (rel < -0.3)
    labels, count = ndimage.label(nearer)
    largest = np.bincount(labels.ravel())[1:].max() if count else 0
    far = np.median(game[nearer]) / 100 if nearer.any() else 0
    print(f"{os.path.basename(path):>13} {n:7d} {pct(within):6.1f} {pct(farther):7.1f} {pct(nearer):6.2f} {pct(nohit):6.1f} | "
          f"{' ':10} {pct(near_small):5.2f} {pct(near_mid):5.2f} {pct(near_big):5.2f} | {' ':8} {count:4d} {largest:7d} | {far:6.1f}")
