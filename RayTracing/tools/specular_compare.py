"""The game's specular against stage 6's path-traced reference (docs/plan.md, stage 6, "The path tracer's first
piece").

specular_compare.py <reference_specular.bin> <game_specular.bin> [png prefix]
  reference: probes_test --specular-reference <prefix> writes <prefix>_specular.bin, float32 x 8 a reference pixel
             (every fourth pixel each way, at 4 i + 2, 4 j + 2) in rows of 480 at 1920 x 1080: the first run's light
             (pre-exposed rgb), the roughness the composite shades with, the second run's, 1 where the tests' scene
             holds the pixel.
  game:      composite_test <dxc> <manifest> --specular-out <file>, float32 rgb a pixel of the view: the composite's
             output less the same with SSR (0, 0, 0, 1), pre-exposed.
Per 64 px tile, on the pixels the tests' scene holds and of a roughness class (below 0.4, below 0.6, all), the game's
luminance sum over the reference's minus 1, at the 10th, 50th and 90th percentiles of the tiles with light (at least 32
of the class's reference pixels and a thousandth of the brightest tile's reference). With a prefix, grey pictures at the
reference's size: the reference, the game's (log2 of the luminance, the same scale), and the game's over the reference
(log2, mid grey 1:1, white 4x brighter, black 4x darker).
"""
import sys

import numpy as np

W, H, STEP = 1920, 1080, 4
RW, RH = W // STEP, H // STEP
LUM = np.array([0.2126, 0.7152, 0.0722])

ref = np.fromfile(sys.argv[1], dtype=np.float32).reshape(RH, RW, 8)
game_full = np.fromfile(sys.argv[2], dtype=np.float32).reshape(H, W, 3)
ys = np.arange(RH) * STEP + STEP // 2
xs = np.arange(RW) * STEP + STEP // 2
game = game_full[np.ix_(ys, xs)]
ref_l = ((ref[..., 0:3] + ref[..., 4:7]) / 2) @ LUM
game_l = game @ LUM
rough = ref[..., 3]
fits = ref[..., 7] > 0
T = 64 // STEP
print(f"the reference's pixels the tests' scene holds: {fits.mean():.3f}; roughness on them 10/50/90th "
      f"{np.percentile(rough[fits], [10, 50, 90]).round(3)}")
for label, limit in [("below 0.4", 0.4), ("below 0.6", 0.6), ("all", 9)]:
    m = fits & (rough < limit)
    ratios, refs = [], []
    for ty in range(0, RH, T):
        for tx in range(0, RW, T):
            mm = m[ty:ty + T, tx:tx + T]
            if mm.sum() < 32:
                continue
            refs.append(ref_l[ty:ty + T, tx:tx + T][mm].sum())
            ratios.append(game_l[ty:ty + T, tx:tx + T][mm].sum())
    refs, games = np.array(refs), np.array(ratios)
    keep = refs > refs.max() * 1e-3 if refs.size else refs
    r = games[keep] / refs[keep] - 1 if refs.size else np.array([])
    share = m.sum() / max(1, fits.sum())
    if r.size:
        print(f"  roughness {label}: {share:.3f} of those pixels, {r.size} tiles; the game's over the reference minus 1 "
              f"at the 10th, 50th, 90th percentiles {np.percentile(r, 10):+.3f} {np.percentile(r, 50):+.3f} "
              f"{np.percentile(r, 90):+.3f}; over all its pixels {games[keep].sum() / refs[keep].sum() - 1:+.3f}")
    else:
        print(f"  roughness {label}: {share:.3f} of those pixels, no tile with 32")
# The specular's share of the picture is not here (the diffuse is the composite's other part): see the game's mean.
print(f"  the game's specular luminance mean {game_l[fits].mean():.4g}, the reference's {ref_l[fits].mean():.4g}")
if len(sys.argv) > 3:
    from PIL import Image

    top = np.percentile(np.concatenate([ref_l[fits], game_l[fits]]), 99.5)

    def grey(l):
        v = np.clip(np.log2(np.maximum(l, top * 2 ** -12) / top) / 12 + 1, 0, 1)
        return (v * 255).astype(np.uint8)

    Image.fromarray(grey(ref_l)).save(sys.argv[3] + "_reference.png")
    Image.fromarray(grey(game_l)).save(sys.argv[3] + "_game.png")
    ratio = np.log2(np.maximum(game_l, 1e-9) / np.maximum(ref_l, 1e-9))
    v = np.clip(ratio / 4 + 0.5, 0, 1)
    v[~fits] = 0.5
    Image.fromarray((v * 255).astype(np.uint8)).save(sys.argv[3] + "_ratio.png")
