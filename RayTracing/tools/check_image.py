"""The depth check's distances as a grayscale picture: the game's distance, ours, and where they agree.

check_image.py CHECK_BIN OUT_PNG
  CHECK_BIN: a check dump (uint32 samples_x, samples_y, then per sample float32 ours, the game's; cm, -1 for a miss or
  the sky), from the add-on's DumpFolder or tests/manager_test.cpp --image.
Three panels side by side, all by brightness (no hue): the game's distance and ours (log scale, near = bright; a miss
or the sky black), then the agreement: white where ours is within 1% of the game's, mid gray where ours is farther
(the game draws something we do not have), black where ours is nearer (our geometry where the game shows something
farther: the error case), and a fine checkerboard where we hit nothing.
"""
import sys

import numpy as np
from PIL import Image

raw = open(sys.argv[1], "rb").read()
w, h = np.frombuffer(raw, np.uint32, 2)
d = np.frombuffer(raw, np.float32, int(w) * int(h) * 2, 8).reshape(int(h), int(w), 2)
ours, game = d[..., 0], d[..., 1]


def shade(t, lo, hi):
    out = np.zeros(t.shape, np.uint8)
    ok = t > 0
    v = (np.log(np.clip(t[ok], lo, hi)) - np.log(lo)) / (np.log(hi) - np.log(lo))
    out[ok] = (255 * (1 - v) * 0.85 + 38).astype(np.uint8)
    return out


valid = np.concatenate([ours[ours > 0], game[game > 0]])
lo, hi = (np.percentile(valid, 1), np.percentile(valid, 99)) if valid.size else (1, 1e5)
agree = np.zeros(ours.shape, np.uint8)
both = (ours > 0) & (game > 0)
rel = np.zeros(ours.shape, np.float32)
rel[both] = (ours[both] - game[both]) / game[both]
agree[both & (np.abs(rel) <= 0.01)] = 255
agree[both & (rel > 0.01)] = 128
agree[both & (rel < -0.01)] = 0
yy, xx = np.indices(ours.shape)
miss = (ours <= 0) & (game > 0)
agree[miss] = np.where((xx[miss] + yy[miss]) % 2 == 0, 90, 30)
gap = np.full((int(h), 8), 255, np.uint8)
panel = np.hstack([shade(game, lo, hi), gap, shade(ours, lo, hi), gap, agree])
Image.fromarray(panel).resize((panel.shape[1] * 2, panel.shape[0] * 2), Image.NEAREST).save(sys.argv[2])
total = int(game.size)
print(f"{w} x {h} samples: within 1% {np.mean(both & (np.abs(rel) <= 0.01)) * 100:.1f}%, ours farther "
      f"{np.mean(both & (rel > 0.01)) * 100:.1f}%, ours nearer {np.mean(both & (rel < -0.01)) * 100:.2f}%, we hit nothing "
      f"{np.mean(miss) * 100:.1f}%; distances {lo:.0f}-{hi:.0f} cm -> {sys.argv[2]}")
