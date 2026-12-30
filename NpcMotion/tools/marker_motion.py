"""Offline experiment on 4K Slate BGRA8 crops. No game hooks or screen-colour detection.

marker_motion.py CLIP.npz [--preview FILE.png] [--stride 2]
CLIP contains 'ui' (frames x height x width x 4, uint8, original pixel scale).
Use a constant-rate clip.
Predict halfway positions from the endpoints, then check against the withheld UI.
"""

import argparse
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw

Point = tuple[float, float]


Y, X = np.ogrid[-25:26, -25:26]
RADIUS = np.abs(X) + np.abs(Y)
DIAMOND = RADIUS <= 19
OUTSIDE = RADIUS >= 29


def markers(ui: np.ndarray) -> list[Point]:
    # Alpha in CompositeSDRTexture stores transmittance. The short gap between
    # the diamond and the square at the head of the stem separates components.
    mask = np.asarray(ui[:, :, 3] < 215, dtype=np.uint8)
    boxes = cv2.connectedComponentsWithStats(mask)[2][1:]
    found: list[Point] = []
    for x, y, w, h, _ in boxes:
        if not (4 <= w <= 8 and h >= 48):
            continue
        # Two diamonds can form one connected shape. Locate each by its stem cap
        # and verify a solid diamond with clear space along the outer diagonals.
        cx, cy = int(x + w // 2), int(y) - 28
        if cx < 25 or cy < 25 or cx + 25 >= mask.shape[1]:
            continue
        patch = mask[cy - 25 : cy + 26, cx - 25 : cx + 26]
        if patch[DIAMOND].mean() >= 0.96 and patch[OUTSIDE].mean() < 0.42:
            found.append((float(cx), float(cy)))
    return found


def near(p: Point, q: Point, radius: float) -> bool:
    return (p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 <= radius**2


def pairs(left: list[Point], right: list[Point]):
    # An isolated pair can disambiguate a nearby pair of overlapping diamonds.
    # Only use consensus from unambiguous tracks, never predict a missing endpoint.
    def unique(offset: Point, radius: float):
        predicted = [(a[0] + offset[0], a[1] + offset[1]) for a in left]
        for a, guess in zip(left, predicted, strict=True):
            candidates = [b for b in right if near(guess, b, radius)]
            if len(candidates) == 1:
                b = candidates[0]
                if sum(near(other, b, radius) for other in predicted) == 1 and near(a, b, 28):
                    yield a, b

    seeds = list(unique((0, 0), 28))
    yield from seeds
    if seeds and len(seeds) < min(len(left), len(right)):
        offsets = [(b[0] - a[0], b[1] - a[1]) for a, b in seeds]
        dx, dy = np.median(offsets, axis=0)
        if all(near(v, (dx, dy), 4) for v in offsets):
            for a, b in unique((dx, dy), 5):
                if all(a != x and b != y for x, y in seeds):
                    yield a, b


def midpoint(a: Point, b: Point) -> Point:
    return ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)


def preview(ui: np.ndarray, index: int, stride: int, a: Point, b: Point, file: Path):
    """Compare a single isolated marker on a neutral background at native scale."""
    cx, cy = map(round, midpoint(a, b))
    cols = []
    for j in (index - stride, index, index + stride):
        patch = ui[j, cy - 42 : cy + 215, cx - 43 : cx + 43].astype(np.float32)
        # Preview only. Display transfers do not affect the measured positions.
        cols.append(patch[:, :, 2::-1] + patch[:, :, 3:4] * 0.22)
    first, actual, last = cols

    def shift(pixels, dx, dy):
        return cv2.warpAffine(pixels, np.float32([[1, 0, dx], [0, 1, dy]]), (86, 257), borderMode=cv2.BORDER_REPLICATE)

    dx, dy = (b[0] - a[0]) / 2, (b[1] - a[1]) / 2
    moved = (shift(first, dx, dy) + shift(last, -dx, -dy)) / 2
    out = Image.new("RGB", (5 * 172, 552))
    for i, (label, img) in enumerate(
        zip(
            ["Start", "Plain blend", "Tracked", "Actual middle", "End"],
            [first, (first + last) / 2, moved, actual, last],
            strict=True,
        )
    ):
        out.paste(
            Image.fromarray(img.clip(0, 255).astype("uint8")).resize((172, 514), Image.Resampling.NEAREST),
            (i * 172, 38),
        )
        ImageDraw.Draw(out).text((i * 172 + 12, 8), label, font_size=17)
    out.save(file)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clip", type=Path)
    parser.add_argument("--stride", type=int, default=1)
    parser.add_argument("--preview", type=Path)
    args = parser.parse_args()
    with np.load(args.clip) as clip:
        ui = clip["ui"]
    s = args.stride
    if s <= 0 or ui.ndim == 0 or 2 * s >= len(ui):
        parser.error("need at least 2 * stride + 1 frames and positive stride")
    if ui.ndim != 4 or ui.shape[3] != 4 or ui.dtype != np.uint8:
        parser.error("expected uint8 BGRA frames")
    points = [markers(frame) for frame in ui]
    errors = []
    attempted = available = 0
    best = None
    for i in range(s, len(ui) - s):
        available += len(points[i])
        candidates = list(pairs(points[i - s], points[i + s]))
        for a, b in candidates:
            attempted += 1
            xy = midpoint(a, b)
            targets = [q for q in points[i] if near(xy, q, 14)]
            if len(targets) != 1 or sum(near(midpoint(u, v), targets[0], 14) for u, v in candidates) != 1:
                continue
            q = targets[0]
            errors.append([np.hypot(x - q[0], y - q[1]) for x, y in [a, xy]])
            if (
                args.preview
                and 43 <= xy[0] < ui.shape[2] - 43
                and 42 <= xy[1] < ui.shape[1] - 215
                and all(
                    r == pt or abs(r[0] - pt[0]) > 83 for k, pt in [(i - s, a), (i, q), (i + s, b)] for r in points[k]
                )
            ):
                distance = np.hypot(a[0] - b[0], a[1] - b[1])
                if best is None or distance > best[0]:
                    best = (distance, i, a, b)
    print(f"{args.clip}: {available} middle detections, {attempted} predictions, {len(errors)} matched")
    if errors:
        print("median / p95 px (hold, track)", np.percentile(errors, [50, 95], axis=0).round(2).tolist())
    if args.preview:
        if not best:
            parser.error("no isolated marker for preview")
        _, i, a, b = best
        print(f"preview frame {i}, {a} to {b}")
        preview(ui, i, s, a, b, args.preview)


if __name__ == "__main__":
    main()
