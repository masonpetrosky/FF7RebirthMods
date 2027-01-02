"""Measure stationary clothing blackouts and brief ground dimming in Gongaga.

Use the unmodified HDR10 film from the 4K camera in docs/lighting-tests.md, with
the step starting as the four-second walk ends. The location and camera matter.
Check a still to confirm the reported boxes cover the pale dress and red jacket.
Use --ground with a crop at the gate before the walk. Compare captures at the same scale.
This measures sudden losses of light. Motion at a mask edge can give false positives.
"""
# SPDX-License-Identifier: MIT

import argparse
from pathlib import Path

import film
import numpy as np
from frame_capture import PQ10_TO_NITS
from scipy import ndimage


def measure_ground(frames, meta, times):
    """Look for a loss of green light between two brighter reference frames."""
    scale = meta["scale"]
    if len(frames) < 5 or scale < 1:
        raise ValueError("expected at least five frames of the stationary path and a positive scale")
    worst = None
    # Bound memory for large crops. Include two reference frames on each side of every batch.
    batch = max(1, 5_000_000 // (meta["height"] * meta["width"]))
    samples, affected, moderate = 0, 0, 0
    total = 0.0
    for start in range(2, len(frames) - 2, batch):
        green = PQ10_TO_NITS[(frames[start - 2 : start + batch + 2] >> 10) & 1023]
        reference = np.minimum(green[:-4], green[4:])
        ratio = np.where(reference > 3, (green[2:-2] + 0.01) / (reference + 0.01), 1)
        dark = ratio < 0.25
        samples += np.count_nonzero(dark)
        affected += np.count_nonzero(dark.any(axis=(1, 2)))
        moderate += np.count_nonzero((ratio < 0.5).any(axis=(1, 2)))
        total += green[2:-2].sum(dtype=np.float64)
        i, y, x = np.unravel_index(ratio.argmin(), ratio.shape)
        if ratio[i, y, x] < 1 and (worst is None or ratio[i, y, x] < worst[0]):
            worst = (ratio[i, y, x], start + i, x, y)
    print("ground", len(frames) - 4, "frames scored,", samples, "samples below 25% in", affected, "frames")
    mean = total / frames[2:-2].size
    print(f"scale {scale}, {moderate} frames below 50% including severe dips, mean green {mean:.3f} nits")
    if worst is not None:
        value, i, x, y = worst
        triplet = PQ10_TO_NITS[(frames[i - 1 : i + 2, y, x] >> 10) & 1023]
        print(
            f"lowest {value:.2%} at frame {i} {times[i][1]}",
            "output pixel",
            meta["crop"][0] + x * scale,
            meta["crop"][1] + y * scale,
            "consecutive green nits",
            triplet.round(2),
        )


def measure(folder, name, ground=False):
    meta, raw, _, times = film.load(folder, name)
    n = len(times)
    if (
        n != meta["count"]
        or not n
        or meta["every"] != 1
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
    ):
        raise ValueError("expected an every-present HDR10 film with matching timestamps")
    t = (np.array([q for q, _ in times]) - times[0][0]) / meta["qpc_frequency"]
    if np.any(np.diff(t) < 0):
        raise ValueError("out-of-order film timestamps")
    frames = np.memmap(raw, "<u4", "r", shape=(n, meta["height"], meta["width"]))
    if ground:
        return measure_ground(frames, meta, times)
    if t[-1] < 26:
        raise ValueError("expected at least 26 seconds after stopping")
    valid = (t >= 7) & (t <= 26)
    x0, y0 = meta["crop"][:2]
    scale = meta["scale"]
    left, right = [(x - x0) // scale for x in (2340, 3030)]
    top, bottom = [(y - y0) // scale for y in (930, 1770)]
    if not (0 <= left < right <= frames.shape[2] and 0 <= top < bottom <= frames.shape[1]):
        raise ValueError("film crop does not include the test area")
    area = frames[:, top:bottom, left:right]
    sample = area[np.flatnonzero(valid)[::8]]
    r, g, b = [np.median((sample >> i) & 1023, axis=0) for i in [0, 10, 20]]
    masks = {
        "dress": (g > 400) & (b >= g) & (r >= g) & (r < g * 1.18),
        "jacket": (r > g * 1.30) & (b < r * 0.85) & (g < 305) & (r > 160),
    }
    print(folder, name, n, "presents,", int(valid.sum()), "in seconds 7 to 26")
    for title, mask in masks.items():
        labels, _ = ndimage.label(mask)
        sizes = np.bincount(labels.ravel())
        sizes[0] = 0
        if not sizes.max():
            raise ValueError(f"missing {title}")
        region = labels == sizes.argmax()
        y, x = np.nonzero(region)
        core = ndimage.binary_erosion(region, iterations=max(1, 16 // scale))
        px = area[:, core]
        if px.shape[1] < 20:
            raise ValueError(f"too few interior pixels on {title}")
        # Decode PQ before the BT.2020 luminance calculation.
        lum = (
            0.2627 * PQ10_TO_NITS[px & 1023]
            + 0.678 * PQ10_TO_NITS[(px >> 10) & 1023]
            + 0.0593 * PQ10_TO_NITS[(px >> 20) & 1023]
        )
        baseline = np.median(lum[valid], axis=0)
        dark = (lum < baseline * 0.25).mean(axis=1)
        medians = np.median(lum[valid], axis=1)
        bad = (dark > 0.25) & valid
        events = np.flatnonzero(np.diff(np.r_[False, bad].astype(int)) == 1)
        worst = int(np.where(valid, dark, -1).argmax())
        print(
            title,
            "film box",
            x.min() + left,
            y.min() + top,
            x.max() + left,
            y.max() + top,
            "pixels",
            px.shape[1],
            "nits min/median",
            np.percentile(medians, [0, 50]).round(2),
            "worst share",
            round(float(dark[worst]), 3),
            "at",
            worst,
            times[worst][1],
            "events",
            len(events),
            "frames",
            int(bad.sum()),
            "first starts",
            events[:10],
        )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--step", default="still")
    parser.add_argument("--ground", action="store_true", help="score transient dips on the path before the walk")
    args = parser.parse_args()
    measure(args.folder, args.step, args.ground)
