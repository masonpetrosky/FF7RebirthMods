import numpy as np
from PIL import Image


def pfm(p):
    f = open(p, "rb"); f.readline(); w, h = map(int, f.readline().split()); f.readline()
    return np.flipud(np.frombuffer(f.read(), "<f4").reshape(h, w, 3)).copy()


L = np.array([0.2126, 0.7152, 0.0722], np.float32)
for name in ["lvl_hall", "lvl_market"]:
    base = r"captures/f9367_runs/" + name
    B, P = pfm(base + "_bake.pfm") @ L, pfm(base + "_probes.pfm") @ L
    h, w = B.shape
    T = 64
    th, tw = h // T, w // T
    bt = B[:th * T, :tw * T].reshape(th, T, tw, T).mean((1, 3))
    pt = P[:th * T, :tw * T].reshape(th, T, tw, T).mean((1, 3))
    valid = (bt > 1e-4) & (pt > 1e-5)
    print(f"== {name}: tiles {valid.sum()}, bake/ours sums {bt[valid].sum() / pt[valid].sum():.2f}x, "
          f"per tile 10/50/90: {np.percentile(bt[valid] / pt[valid], [10, 50, 90]).round(2)}")
    for region in (None, 8, 4):  # whole view, 8x8-tile (512 px) regions, 4x4-tile (256 px)
        add_err, mul_err, both_err = [], [], []
        ry = [(0, th)] if region is None else [(i, min(i + region, th)) for i in range(0, th, region)]
        rx = [(0, tw)] if region is None else [(i, min(i + region, tw)) for i in range(0, tw, region)]
        for y0, y1 in ry:
            for x0, x1 in rx:
                v = valid[y0:y1, x0:x1]
                if v.sum() < 4:
                    continue
                b, p = bt[y0:y1, x0:x1][v], pt[y0:y1, x0:x1][v]
                c = max(0.0, np.median(b - p))           # additive: ours + a floor
                g = b.sum() / p.sum()                     # multiplicative: ours x a gain
                A = np.vstack([p, np.ones_like(p)]).T     # both: a x ours + c (least squares, c >= 0)
                a_, c_ = np.linalg.lstsq(A, b, rcond=None)[0]
                if c_ < 0:
                    a_, c_ = g, 0.0
                add_err += list(np.abs(p + c - b) / b)
                mul_err += list(np.abs(g * p - b) / b)
                both_err += list(np.abs(a_ * p + c_ - b) / b)
        lab = "whole view" if region is None else f"{region * T} px regions"
        print(f"  {lab:16s} |model - bake| / bake per tile, median / 90th: add a floor "
              f"{np.median(add_err):.2f} / {np.percentile(add_err, 90):.2f}; scale "
              f"{np.median(mul_err):.2f} / {np.percentile(mul_err, 90):.2f}; both "
              f"{np.median(both_err):.2f} / {np.percentile(both_err, 90):.2f}")
    # a picture: bake | ours (cascades) | ours + the whole view's floor, one exposure
    s = np.percentile(B, 99)
    c = max(0.0, np.median(bt[valid] - pt[valid]))
    def t(x, s=s):
        return (np.clip(x / s, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
    Image.fromarray(np.concatenate([t(B), t(P), t(P + c)], 1)[::4, ::4]).save(base + "_levels.png")
