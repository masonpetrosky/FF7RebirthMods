"""Candidates' specular against stage 6's path-traced reference (docs/plan.md, stage 6, "The path tracer's first
piece", "Our reflections, offline").

specular_compare.py <reference_specular.bin> <name>=<candidate.bin> [<name>=<candidate.bin> ...] [--png <prefix>]
  reference: probes_test --specular-reference <prefix> writes <prefix>_specular.bin, float32 x 8 a reference pixel
             (every fourth pixel each way, at 4 i + 2, 4 j + 2) in rows of 480 at 1920 x 1080: the first run's light
             (pre-exposed rgb), the roughness the composite shades with, the second run's, 1 where the tests' scene
             holds the pixel.
  candidate: float32 rgb, pre-exposed, either a pixel of the view (composite_test --specular-out: the game's) or a
             reference pixel (probes_test --reflections: ours).
Per 64 px tile, on the pixels the tests' scene holds and of a roughness class (below 0.4, 0.4-0.6, above 0.6, all),
each candidate's luminance sum over the reference's minus 1, at the 10th, 50th and 90th percentiles of the tiles with
light (at least 32 of the class's reference pixels and a thousandth of the brightest tile's reference), and over all
the class's pixels. With --png, grey pictures at the reference's size: the reference and each candidate (log2 of the
luminance, one scale), and each candidate over the reference (log2, mid grey 1:1, white 4x brighter, black 4x darker).
"""
import sys

import numpy as np

W, H, STEP = 1920, 1080, 4
RW, RH = W // STEP, H // STEP
LUM = np.array([0.2126, 0.7152, 0.0722])
T = 64 // STEP

args = sys.argv[1:]
png = None
if "--png" in args:
    k = args.index("--png")
    png = args[k + 1]
    del args[k:k + 2]
ref = np.fromfile(args[0], dtype=np.float32).reshape(RH, RW, 8)
ref_l = ((ref[..., 0:3] + ref[..., 4:7]) / 2) @ LUM
rough = ref[..., 3]
fits = ref[..., 7] > 0
ys = np.arange(RH) * STEP + STEP // 2
xs = np.arange(RW) * STEP + STEP // 2
candidates = []
for arg in args[1:]:
    name, path = arg.split("=", 1)
    data = np.fromfile(path, dtype=np.float32)
    if data.size == W * H * 3:
        data = data.reshape(H, W, 3)[np.ix_(ys, xs)]
    else:
        data = data.reshape(RH, RW, 3)
    candidates.append((name, data @ LUM))
print(f"the reference's pixels the tests' scene holds: {fits.mean():.3f}; roughness on them 10/50/90th "
      f"{np.percentile(rough[fits], [10, 50, 90]).round(3)}")
for label, lo, hi in [("below 0.4", 0, 0.4), ("0.4-0.6", 0.4, 0.6), ("above 0.6", 0.6, 9), ("all", 0, 9)]:
    m = fits & (rough >= lo) & (rough < hi)
    print(f"  roughness {label}: {m.sum() / max(1, fits.sum()):.3f} of those pixels")
    refs, sums = [], {name: [] for name, _ in candidates}
    for ty in range(0, RH, T):
        for tx in range(0, RW, T):
            mm = m[ty:ty + T, tx:tx + T]
            if mm.sum() < 32:
                continue
            refs.append(ref_l[ty:ty + T, tx:tx + T][mm].sum())
            for name, cand in candidates:
                sums[name].append(cand[ty:ty + T, tx:tx + T][mm].sum())
    refs = np.array(refs)
    if refs.size == 0:
        print("    no tile with 32")
        continue
    keep = refs > refs.max() * 1e-3
    for name, _ in candidates:
        c = np.array(sums[name])[keep]
        r = c / refs[keep] - 1
        print(f"    {name:<8} {keep.sum()} tiles, over the reference minus 1 at the 10th, 50th, 90th percentiles "
              f"{np.percentile(r, 10):+.3f} {np.percentile(r, 50):+.3f} {np.percentile(r, 90):+.3f}; over all its "
              f"pixels {c.sum() / refs[keep].sum() - 1:+.3f}")
if png:
    from PIL import Image

    top = np.percentile(ref_l[fits], 99.5)

    def grey(l):
        v = np.clip(np.log2(np.maximum(l, top * 2 ** -12) / top) / 12 + 1, 0, 1)
        return (v * 255).astype(np.uint8)

    Image.fromarray(grey(ref_l)).save(png + "_reference.png")
    for name, cand in candidates:
        Image.fromarray(grey(cand)).save(png + "_" + name + ".png")
        v = np.clip(np.log2(np.maximum(cand, 1e-9) / np.maximum(ref_l, 1e-9)) / 4 + 0.5, 0, 1)
        v[~fits] = 0.5
        Image.fromarray((v * 255).astype(np.uint8)).save(png + "_" + name + "_ratio.png")
