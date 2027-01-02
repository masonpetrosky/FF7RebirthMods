"""Measure patch noise in held HDR10 shots and the stationary grid in Kalm.

Use the analysis Python and the camera in docs/lighting-tests.md. Each crop must cover
the selected box at native 4K coordinates. Hold the clock and allow RR to settle before
each step. For a different held shot, use --rect LEFT TOP RIGHT BOTTOM in display pixels
(right and bottom excluded). An animated character or camera movement invalidates the
temporal comparison.
"""

import argparse
from itertools import pairwise
from pathlib import Path

import cv2
import film
import numpy as np
from frame_capture import DXGI_R10G10B10A2_UNORM, PQ10_TO_NITS, pq_encode

# Display coordinates, exclusive right and bottom. The grid box excludes the HUD and bags.
BOXES = {
    "grid": (3200, 682, 3632, 794),
    "wall": (2680, 360, 2950, 802),
    "left": (1376, 264, 1472, 396),
    "hair": (1536, 416, 1680, 568),
    "tips": (1512, 336, 1712, 432),
}


def patch_noise(pq):
    """Temporal movement of 8x8 means relative to the region, discounting uniform exposure changes."""
    frames, height, width = pq.shape
    nx, ny = width // 8, height // 8
    cells = pq[:, : ny * 8, : nx * 8].reshape(frames, ny, 8, nx, 8).mean((2, 4))
    cells -= cells.mean((1, 2), keepdims=True)
    return float(np.median(cells.std(0)))


def grid_percent(nits):
    """RMS of the four screen-locked Fourier components seen on the plaster, as % of mean luminance."""
    height, width = nits.shape[1:]
    if height % 8 or width % 8:
        raise ValueError("Grid measurements require whole eight-pixel periods")
    # Average first so a moving grain peak cannot masquerade as a stationary pattern.
    mean = nits.mean(0, dtype=np.float64)
    level = mean.mean()
    if level <= 0:
        raise ValueError("The wall is black")
    detail = mean - cv2.GaussianBlur(mean, (0, 0), 6)
    spectrum = np.fft.rfft2(detail) / detail.size
    u, v = width // 8, height // 8
    peaks = spectrum[[v, -v, 0, 2 * v], [u, u, 2 * u, 0]]
    # Each frequency has a conjugate of equal power on the other half of the spectrum.
    return float(100 * np.sqrt(2 * np.vdot(peaks, peaks).real) / level)


def read_box(folder, step, box):
    meta, raw, size, times = film.load(folder, step)
    n, w, h = meta["count"], meta["width"], meta["height"]
    x, y, end_x, end_y = meta["crop"]
    if (
        meta["dxgi_format"] != DXGI_R10G10B10A2_UNORM
        or meta["color_space"] != "hdr10_pq"
        or meta["bytes_per_pixel"] != 4
        or meta["every"] != 1
        or meta["scale"] != 1
        or (end_x - x, end_y - y) != (w, h)
    ):
        raise ValueError(f"{step} needs consecutive native HDR10 frames")
    if n < 32 or n != meta["frames"] or Path(raw).stat().st_size != size * n or len(times) != n:
        raise ValueError(f"{step} is short or incomplete")
    if len(set(film.cuts_of(folder, step))) != 1 or any(a[0] >= b[0] for a, b in pairwise(times)):
        raise ValueError(f"{step} contains cuts or invalid timestamps")
    left, top, right, bottom = BOXES[box] if isinstance(box, str) else box
    if not isinstance(box, str) and (
        right - left < 16 or bottom - top < 16 or (right - left) % 8 or (bottom - top) % 8
    ):
        raise ValueError("Use at least two whole 8-pixel blocks along each axis")
    if not (x <= left < right <= end_x and y <= top < bottom <= end_y):
        raise ValueError(f"{step} does not cover the {box} box")
    frames = np.memmap(raw, mode="r", dtype="<u4", shape=(n, h, w))
    pixels = frames[:, top - y : bottom - y, left - x : right - x]
    if np.any(np.all(pixels[1:] == pixels[:-1], axis=(1, 2))):
        raise ValueError(f"{step} contains repeated images")
    return (
        PQ10_TO_NITS[pixels & 1023] * 0.2627
        + PQ10_TO_NITS[(pixels >> 10) & 1023] * 0.6780
        + PQ10_TO_NITS[(pixels >> 20) & 1023] * 0.0593
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("steps", nargs="+")
    area = parser.add_mutually_exclusive_group()
    area.add_argument("--box", choices=BOXES, default="grid")
    area.add_argument("--rect", nargs=4, type=int, metavar=("LEFT", "TOP", "RIGHT", "BOTTOM"))
    args = parser.parse_args()
    box = args.rect or args.box
    print("step frames nits patch_PQx10000 detail_PQx10000 grid_percent")
    for step in args.steps:
        nits = read_box(args.folder, step, box)
        pq = pq_encode(nits) * 10000
        mean = pq.mean(0)
        detail = np.abs(mean - cv2.GaussianBlur(mean, (0, 0), 2)).mean()
        grid = f"{grid_percent(nits):.3f}" if box == "grid" else "-"
        print(f"{step} {len(nits)} {nits.mean():.3f} {patch_noise(pq):.3f} {detail:.3f} {grid}")


if __name__ == "__main__":
    main()
