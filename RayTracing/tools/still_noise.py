"""Noise over time in a still capture (frame capturer steps of consecutive frames, camera and scene at rest):
still_noise.py FOLDER STEP                      the whole picture: <step>_noise.png (a quarter size), and the numbers
still_noise.py FOLDER STEP --box X0,Y0,X1,Y1    a region at full size: <step>_box_X0_Y0.png = four panels side by side:
                                                frames 0 and 1, the mean of all frames, and the noise picture
[--other STEP2]   the same numbers and panels for a second step of the same view beside the first (e.g. the add-on off)
[--during ROUTE.json:N[:SKIP[:UNTIL]]]   STEP is a film of a route (../tools/route_session.py --film): only its frames
                  in the route's step N, a wait (from 0; without the step's first 0.4 s or SKIP seconds, and only up
                  to UNTIL seconds into it); the pictures are then named <step>_sN_...
[--out DIR] [--zoom N]

What is measured, per pixel, on PQ luminance (perceptually even: 0.01 is a just visible step in the mid tones, no hue
used anywhere): the frames' spread about a line fitted through them in time (so a slow change, an idle animation or a
light that drifts, counts little), `noise`. The noise picture is gray = noise, white at 0.03 PQ. Sparkle: a pixel in
one frame brighter than the median of its frames by more than 0.08 PQ (about a stop in the mid tones) and than its
neighbour frames: a one-frame flash, counted per frame and megapixel.
Printed for the picture or each box: the median and the 95th and 99th percentile of the noise, the share of pixels over
0.01 and 0.03, and the sparkles a frame.
"""

import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import film
from frame_capture import decode_frame_to_scrgb, pq_encode, to_sdr

WHITE = 0.03
SPARKLE = 0.08


def load(folder, step, box, during=""):
    """The step's frames (with `during`: those of that route step), cut to the box: PQ luminance (N, H, W) float32,
    and the first two frames and the mean as SDR."""
    meta = json.load(open(os.path.join(folder, f"{step}.json"), encoding="utf-8"))
    w, h = meta["width"], meta["height"]
    frame_bytes = w * h * meta["bytes_per_pixel"]
    raw = os.path.join(folder, f"{step}.raw")
    first, n = 0, os.path.getsize(raw) // frame_bytes
    if during:
        first, last = film.frames_during(film.load(folder, step)[3], during)
        n = last - first + 1
    x0, y0, x1, y1 = box or (0, 0, w, h)
    lum = np.empty((n, y1 - y0, x1 - x0), np.float32)
    shown = []
    total = np.zeros((y1 - y0, x1 - x0, 3), np.float64)
    with open(raw, "rb") as f:
        f.seek(first * frame_bytes)
        for i in range(n):
            rgb = decode_frame_to_scrgb(
                f.read(frame_bytes), w, h, meta["dxgi_format"], meta.get("color_space", "unknown")
            )[y0:y1, x0:x1]
            lum[i] = pq_encode((0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80.0)
            total += rgb
            if i < 2:
                shown.append(to_sdr(rgb))
    shown.append(to_sdr((total / n).astype(np.float32)))
    return lum, shown


def measure(lum):
    """The per-pixel noise about a line in time, and the one-frame flashes of each frame."""
    n = lum.shape[0]
    t = np.arange(n, dtype=np.float32) - (n - 1) / 2.0
    mean = lum.mean(axis=0)
    slope = np.tensordot(t, lum - mean, axes=(0, 0)) / float((t * t).sum())
    resid = lum - mean - t[:, None, None] * slope
    noise = np.sqrt((resid * resid).sum(axis=0) / max(n - 2, 1))
    median = np.median(lum, axis=0)
    flashes = []
    for i in range(1, n - 1):
        hit = (lum[i] > median + SPARKLE) & (lum[i] > lum[i - 1] + SPARKLE / 2) & (lum[i] > lum[i + 1] + SPARKLE / 2)
        flashes.append(int(hit.sum()))
    return noise, flashes


def describe(name, noise, flashes):
    megapixels = noise.size / 1e6
    per_frame = np.mean(flashes) if flashes else 0.0
    print(
        f"{name}: noise median {np.median(noise):.4f} PQ, p95 {np.percentile(noise, 95):.4f}, p99 "
        f"{np.percentile(noise, 99):.4f}; over 0.01: {100.0 * (noise > 0.01).mean():.1f}%, over 0.03: "
        f"{100.0 * (noise > 0.03).mean():.2f}%; sparkles {per_frame:.1f} a frame ({per_frame / megapixels:.0f} a "
        f"megapixel)"
    )


def gray(noise):
    return np.repeat((np.clip(noise / WHITE, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)[..., None], 3, axis=2)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("step")
    parser.add_argument("--box", action="append", default=[], help="X0,Y0,X1,Y1 in the frame's pixels")
    parser.add_argument("--other", default="", help="a second step of the same view, shown below the first")
    parser.add_argument("--during", default="", help="ROUTE.json:N[:SKIP[:UNTIL]]: a film's frames in that route step")
    parser.add_argument("--out", default="")
    parser.add_argument("--zoom", type=int, default=2)
    args = parser.parse_args()
    out = args.out or args.folder
    os.makedirs(out, exist_ok=True)
    steps = [args.step] + ([args.other] if args.other else [])
    part = f"_s{film.during_parts(args.during)[1][0]}" if args.during else ""
    if not args.box:
        for step in steps:
            lum, _ = load(args.folder, step, None, args.during)
            noise, flashes = measure(lum)
            describe(f"{step}{part} ({lum.shape[0]} frames)", noise, flashes)
            h, w = noise.shape
            small = noise[: h // 4 * 4, : w // 4 * 4].reshape(h // 4, 4, w // 4, 4).max(axis=(1, 3))
            path = os.path.join(out, f"{step}{part}_noise.png")
            Image.fromarray(gray(small)).save(path)
            print(f"  {path} (the largest of each 4 x 4 pixels; white = {WHITE} PQ)")
        return
    for text in args.box:
        box = tuple(int(v) for v in text.split(","))
        rows = []
        for step in steps:
            lum, shown = load(args.folder, step, box, args.during)
            noise, flashes = measure(lum)
            describe(f"{step}{part} box {text} ({lum.shape[0]} frames)", noise, flashes)
            rows.append(np.concatenate([*shown, gray(noise)], axis=1))
        picture = Image.fromarray(np.concatenate(rows, axis=0))
        if args.zoom > 1:
            picture = picture.resize((picture.width * args.zoom, picture.height * args.zoom), Image.Resampling.NEAREST)
        path = os.path.join(out, f"{args.step}{part}_box_{box[0]}_{box[1]}.png")
        picture.save(path)
        print(f"  {path}: frame 0, frame 1, the mean, the noise" + (f"; below, {args.other}" if args.other else ""))


if __name__ == "__main__":
    main()
