"""Stage B's noise a pixel (probes_test --screen-noise-dump <prefix>: <prefix>_night.bin or _day.bin, 1920 x 1080,
10 float32 channels; docs/plan.md, stage 5, "The market's far rooms at night"): what the noisiest tenth of the
counted pixels have in common, by distance, history length and light. screen_noise.py <dump.bin> [png prefix]: with a
prefix, the noise, history and light as grey pictures."""
import sys

import numpy as np

W, H, K = 1920, 1080, 10
names = ["noise", "light", "fell", "frames", "spread", "distance", "a8", "a4", "lit", "fits"]
d = np.fromfile(sys.argv[1], dtype=np.float32).reshape(H, W, K)
ch = {n: d[..., i] for i, n in enumerate(names)}
night = bool((ch["lit"] > 0).any())  # by day (the _day dump) every tile counts
mask = ((ch["lit"] > 0) | (not night)) & (ch["fits"] > 0) & (ch["noise"] >= 0)
noise = ch["noise"][mask]
p90 = np.percentile(noise, 90)
print(f"{mask.sum()} {'lamp-lit ' if night else ''}pixels; noise median {np.median(noise):.4f}, 90th {p90:.4f}")
top = mask & (ch["noise"] >= p90)
rest = mask & (ch["noise"] < p90)


def row(label, values_top, values_rest, fmt="{:.3f}"):
    def q(v):
        return " / ".join(fmt.format(x) for x in np.percentile(v, [10, 50, 90])) if v.size else "-"
    print(f"  {label:<28} top tenth {q(values_top):<30} rest {q(values_rest)}")


for n in ["distance", "frames", "spread", "fell", "light"]:
    row(n, ch[n][top], ch[n][rest])
for n in ["a8", "a4"]:
    print(f"  {n} share: top {ch[n][top].mean():.3f}, rest {ch[n][rest].mean():.3f}")
print(f"  fell in any frame: top {(ch['fell'][top] > 0).mean():.3f}, rest {(ch['fell'][rest] > 0).mean():.3f}")
print(f"  fell in all 32: top {(ch['fell'][top] >= 32).mean():.3f}, rest {(ch['fell'][rest] >= 32).mean():.3f}")
# By distance band: the noise's median and 90th percentile, and the pixels' share.
for lo, hi in [(0, 20), (20, 40), (40, 60), (60, 80), (80, 1e9)]:
    m = mask & (ch["distance"] >= lo) & (ch["distance"] < hi)
    if m.sum() == 0:
        continue
    v = ch["noise"][m]
    print(f"  {lo:>3}-{hi if hi < 1e9 else 'far':>3} m: {m.sum() / mask.sum():.3f} of the pixels, noise median {np.median(v):.4f}, "
          f"90th {np.percentile(v, 90):.4f}; history frames median {np.median(ch['frames'][m]):.0f}; "
          f"fell any {(ch['fell'][m] > 0).mean():.3f}")
# By history length.
for lo, hi in [(0, 8), (8, 32), (32, 128), (128, 300)]:
    m = mask & (ch["frames"] >= lo) & (ch["frames"] < hi)
    if m.sum() == 0:
        continue
    v = ch["noise"][m]
    print(f"  history {lo:>3}-{hi:<3}: {m.sum() / mask.sum():.3f} of the pixels, noise median {np.median(v):.4f}, 90th "
          f"{np.percentile(v, 90):.4f}")
# By the light (relative to the lamp-lit pixels' median): dim pixels' relative noise.
med = np.median(ch["light"][mask])
for lo, hi in [(0, 0.1), (0.1, 0.3), (0.3, 1), (1, 3), (3, 1e9)]:
    m = mask & (ch["light"] >= lo * med) & (ch["light"] < hi * med)
    if m.sum() == 0:
        continue
    v = ch["noise"][m]
    print(f"  light {lo:>4}-{hi if hi < 1e9 else 'up':<4} x median: {m.sum() / mask.sum():.3f} of the pixels, noise median "
          f"{np.median(v):.4f}, 90th {np.percentile(v, 90):.4f}")
# Which 64 px tiles hold the top tenth.
ty, tx = np.nonzero(top)
tiles = {}
for y, x in zip(ty // 64, tx // 64):
    tiles[(y, x)] = tiles.get((y, x), 0) + 1
lit_tiles = {}
my, mx = np.nonzero(mask)
for y, x in zip(my // 64, mx // 64):
    lit_tiles[(y, x)] = lit_tiles.get((y, x), 0) + 1
print("  tiles (row, col): top-tenth pixels / lamp-lit pixels")
for k in sorted(lit_tiles):
    print(f"    {k}: {tiles.get(k, 0)} / {lit_tiles[k]}")
if len(sys.argv) > 2:
    from PIL import Image

    img = np.clip(ch["noise"] / 0.3, 0, 1)
    img[ch["noise"] < 0] = 0
    Image.fromarray((img * 255).astype(np.uint8)).save(sys.argv[2] + "_noise.png")
    fr = np.clip(ch["frames"] / 256, 0, 1)
    Image.fromarray((fr * 255).astype(np.uint8)).save(sys.argv[2] + "_frames.png")
    li = ch["light"].copy()
    li[li < 0] = 0
    li = np.clip(np.log2(li / max(med, 1e-9) + 1e-6) / 8 + 0.5, 0, 1)
    Image.fromarray((li * 255).astype(np.uint8)).save(sys.argv[2] + "_light.png")
