"""Noise on skin through a camera cut on demand, per capture step (src/gpu/frame_capture.hpp; the step toggle cut=N):
cut_noise.py FOLDER STEP[,STEP...] --region X0,Y0,X1,Y1 [--cut 4] [--out DIR] [--gain 3] [--all-pixels]

Take the steps with the game's time slowed (the Commands Menu open: an idle animation moves a character by more per
frame than the noise to be measured) as `<name>:<frames>:<settle>:<toggles>,cut=<settle + 4>`, so that frame 4 of
each step is the first after the cut (the pair "cut" below then shows the jump; a step whose jump sits one pair
later was cut a present late, read it there).

The skin inside --region is found by itself in each step's last frame before the cut: reddish (red above 2.3 x
green), not blue-poor like wood, and smooth (little fine detail nearby: no hair, no cloth), less a margin. A step
that shows too little skin for that (lighting switched off on it) uses the mask of the step before it.
--all-pixels measures the whole region instead.

Between each pair of consecutive frames, on the masked pixels, the root mean square of the change (without its
largest fiftieth: an edge that moved) of
  grain   the fine detail (the picture less its 5 x 5 mean),
  blotch  the patches (its 9 x 9 mean less its 33 x 33 mean; means over skin only),
as PQ luminance x 1000 (10 is a just visible step in the mid tones) and, in the last two summaries, of the scene's
linear luminance in thousandths of the skin's own mean (to add up the parts of the lighting: their squares add).
A picture at rest changes little; noise that is new each frame shows as its size x 1.4. The pairs before the cut say
how still the step was: compare steps only where those are alike.
Sparkle (bright specks, as on glossy metal: Cloud's sword with --all-pixels and the blade's box as the region) is
counted apart: the masked pixels, per 10000, whose fine detail in a pair's later frame is brighter than the picture at
rest (the median of the four frames before the cut) by more than --speck (20 PQ x 1000: two just visible steps).
Steps named alike up to a trailing letter (c8a, c8b) are repeats of one variant: the summaries give each variant's
median over its repeats.
--out writes per step <step>_mask.png (the region at half size, the skin kept bright) and <step>_cut.png (the frames
-1, 0, 1, 2, 4, 8 around the cut at full size, cropped to the skin's bounding box).
No hue is judged by eye anywhere: the pictures are for shape and brightness.
"""

import argparse
import json
import os
import re
import sys

import cv2
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from frame_capture import decode_frame_to_scrgb, pq_encode, to_sdr

PAIRS = (-3, -2, -1, 0, 1, 2, 3, 4, 6, 8)  # the pair (cut + p, cut + p + 1); -1 is across the cut
SHOWN = (-1, 0, 1, 2, 4, 8)


def load(folder, step, region):
    meta = json.load(open(os.path.join(folder, f"{step}.json"), encoding="utf-8"))
    w, h = meta["width"], meta["height"]
    frame_bytes = w * h * meta["bytes_per_pixel"]
    raw = os.path.join(folder, f"{step}.raw")
    x0, y0, x1, y1 = region
    frames = []
    with open(raw, "rb") as f:
        for _ in range(os.path.getsize(raw) // frame_bytes):
            rgb = decode_frame_to_scrgb(
                f.read(frame_bytes), w, h, meta["dxgi_format"], meta.get("color_space", "unknown")
            )
            frames.append(np.ascontiguousarray(rgb[y0:y1, x0:x1]).astype(np.float32))
    return frames


def linear_luminance(rgb):
    return (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]).astype(np.float32)


def skin_mask(rgb):
    r, g, b = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    lum = linear_luminance(rgb)
    colour = (r > 2.3 * g) & (g < 2.0 * b) & (lum > 0.006) & (g > 0) & (b > 0)
    pq = pq_encode(lum * 80.0).astype(np.float32)
    fine = pq - cv2.blur(pq, (5, 5))
    smooth = np.sqrt(cv2.blur(fine * fine, (15, 15))) < 0.004  # hair, cloth and edges have fine detail nearby
    mask = (colour & smooth).astype(np.uint8)
    mask = cv2.morphologyEx(mask, cv2.MORPH_OPEN, np.ones((9, 9), np.uint8))
    return cv2.erode(mask, np.ones((13, 13), np.uint8)) > 0


def masked_mean(image, mask_f, size):
    """The size x size mean over the masked pixels only (0 where the window holds none)."""
    weight = cv2.blur(mask_f, (size, size))
    return np.where(weight > 1e-4, cv2.blur(image * mask_f, (size, size)) / np.maximum(weight, 1e-4), 0.0)


def bands(image, mask_f):
    grain = image - masked_mean(image, mask_f, 5)
    blotch = masked_mean(image, mask_f, 9) - masked_mean(image, mask_f, 33)
    return grain, blotch


def trimmed_rms(values):
    sq = np.sort(values.astype(np.float64).ravel() ** 2)
    return float(np.sqrt(sq[: max(1, int(sq.size * 0.98))].mean())) if sq.size else float("nan")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("steps")
    parser.add_argument("--region", required=True)
    parser.add_argument("--cut", type=int, default=4)
    parser.add_argument("--out", default="")
    parser.add_argument("--gain", type=float, default=3.0)
    parser.add_argument("--all-pixels", action="store_true")
    parser.add_argument("--speck", type=float, default=20.0)
    args = parser.parse_args()
    region = tuple(int(v) for v in args.region.split(","))
    if args.out:
        os.makedirs(args.out, exist_ok=True)
    head = " ".join(f"{('cut' if p == -1 else f'{p:+d}'):>5s}" for p in PAIRS)
    print(f"{'step':10s} {'skin px':>8s} {'level':>6s}  {head}  grain |  {head}  blotch")
    groups = {}
    order = []
    last_mask = None
    for step in args.steps.split(","):
        frames = load(args.folder, step, region)
        before = frames[max(args.cut - 1, 0)]
        mask = np.ones(before.shape[:2], bool) if args.all_pixels else skin_mask(before)
        if not args.all_pixels and last_mask is not None and mask.sum() < 0.5 * last_mask.sum():
            mask = last_mask
        last_mask = mask
        if mask.sum() < 400:
            print(f"{step:10s} {int(mask.sum()):8d}  too little skin in the region")
            continue
        mask_f = mask.astype(np.float32)
        pq = [pq_encode(linear_luminance(f) * 80.0).astype(np.float32) for f in frames]
        lin = [linear_luminance(f) for f in frames]
        level = float(np.mean([l[mask].mean() for l in lin]))
        pq_bands = [bands(p, mask_f) for p in pq]
        lin_bands = [bands(l, mask_f) for l in lin]
        rows = {"grain": [], "blotch": [], "grain_lin": [], "blotch_lin": [], "sparkle": []}
        rest = np.median(np.stack([pq_bands[i][0] for i in range(max(args.cut - 4, 0), max(args.cut, 1))]), axis=0)
        for p in PAIRS:
            a, b = args.cut + p, args.cut + p + 1
            if a < 0 or b >= len(frames):
                for row in rows.values():
                    row.append(float("nan"))
                continue
            rows["grain"].append(1000 * trimmed_rms((pq_bands[b][0] - pq_bands[a][0])[mask]))
            rows["blotch"].append(1000 * trimmed_rms((pq_bands[b][1] - pq_bands[a][1])[mask]))
            rows["grain_lin"].append(1000 * trimmed_rms((lin_bands[b][0] - lin_bands[a][0])[mask]) / level)
            rows["blotch_lin"].append(1000 * trimmed_rms((lin_bands[b][1] - lin_bands[a][1])[mask]) / level)
            rows["sparkle"].append(1e4 * float((1000 * (pq_bands[b][0] - rest)[mask] > args.speck).mean()))
        print(
            f"{step:10s} {int(mask.sum()):8d} {level:6.3f}  "
            + " ".join(f"{v:5.2f}" for v in rows["grain"])
            + "        |  "
            + " ".join(f"{v:5.2f}" for v in rows["blotch"])
        )
        variant = re.sub(r"[a-z]$", "", step) if re.search(r"\d[a-z]$|off[a-z]$", step) else step
        if variant not in groups:
            groups[variant] = []
            order.append(variant)
        groups[variant].append({k: np.array(v) for k, v in rows.items()} | {"level": level})
        if args.out:
            ys, xs = np.nonzero(mask)
            bx0, bx1 = max(int(xs.min()) - 20, 0), min(int(xs.max()) + 20, mask.shape[1])
            by0, by1 = max(int(ys.min()) - 20, 0), min(int(ys.max()) + 20, mask.shape[0])
            shown = to_sdr(before * args.gain).copy()
            shown[~mask] //= 4
            Image.fromarray(shown[::2, ::2]).save(os.path.join(args.out, f"{step}_mask.png"))
            tiles = [
                to_sdr(frames[min(max(args.cut + k, 0), len(frames) - 1)][by0:by1, bx0:bx1] * args.gain) for k in SHOWN
            ]
            Image.fromarray(np.concatenate(tiles, axis=1)).save(os.path.join(args.out, f"{step}_cut.png"))

    def summary(key, title):
        print(title)
        for variant in order:
            rows = np.array([r[key] for r in groups[variant]])
            med = np.nanmedian(rows, axis=0)
            level = float(np.mean([r["level"] for r in groups[variant]]))
            print(f"{variant:10s} {len(groups[variant]):8d} {level:6.3f}  " + " ".join(f"{v:5.2f}" for v in med))

    if groups:
        summary(
            "blotch", "blotch, PQ x 1000: each variant's median over its repeats (repeats, the skin's linear level)"
        )
        summary("grain", "grain, PQ x 1000")
        summary("blotch_lin", "blotch, linear, thousandths of the skin's level")
        summary("grain_lin", "grain, linear, thousandths of the skin's level")
        summary("sparkle", f"sparkle: pixels per 10000 brighter than at rest by more than {args.speck:g} (PQ x 1000)")


if __name__ == "__main__":
    main()
