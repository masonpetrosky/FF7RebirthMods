"""Check the three separated pickups in a 4K HDR Corel rate-switch crop.

Input NPZ holds frames (N x 400 x W packed HDR10), metadata (the first four
pixels before cropping), and t (the presentation timestamps in seconds).
Capture the stems through rows 166..234. Keep their horizontal order fixed.
Do not use the three-peak model for overlaps, collection or cuts.
"""

import argparse
from pathlib import Path

import cv2
import numpy as np
from fg_hud import light


def groups(metadata):
    """Yield complete rendered-to-rendered intervals, including switches at phase zero."""
    if metadata.ndim != 2 or metadata.shape[1] != 4 or metadata.dtype.kind != "u":
        raise ValueError("expected unsigned phase, cadence, detection and active counts")
    phase, rate, found, active = (metadata & 1023).T
    bad = (rate < 2) | (rate > 6) | (phase >= rate) | (found != 3) | (active != 3)
    if bad.any():
        raise ValueError(f"invalid phase or missing active pickup on pictures {np.flatnonzero(bad).tolist()}")
    first = None
    intervals = []
    for i, (p, n) in enumerate(zip(phase, rate, strict=True)):
        if i and (p != (phase[i - 1] + 1) % rate[i - 1] or (p and n != rate[i - 1])):
            raise ValueError(f"discontinuous pickup phase at picture {i}")
        if p + 1 == n:
            if first is not None:
                intervals.append((first, i))
            first = i
    if not intervals:
        raise ValueError("need at least one complete interval")
    return intervals


def stems(frame):
    strip = frame[166:235]
    contrast = (strip[:, 5:-5] - (strip[:, :-10] + strip[:, 10:]) * 0.5).mean(axis=0)
    peaks = []
    for _ in range(3):
        at = int(contrast.argmax())
        if contrast[at] < 10:
            raise ValueError("missing stem or unsuitable crop")
        peaks.append(at + 5)
        contrast[max(0, at - 80) : at + 81] = -np.inf
    return sorted(peaks)


def check_leaf(packed, x, y, gold, picture, marker):
    """Check the field behind each leaf in the Training Gym view."""
    crop = packed[y - 10 : y + 11, x - 10 : x + 11]
    red_minus_blue = (crop & 1023).astype(np.int32) - ((crop >> 20) & 1023).astype(np.int32)
    contrast = np.median(red_minus_blue)
    if (gold and contrast < 80) or (not gold and abs(contrast) > 30):
        raise ValueError(f"picture {picture}, pickup {marker}: unexpected leaf colour (R-B {contrast:g})")


def measure(frames, metadata, times, heights, gold_right=False):
    if (
        frames.ndim != 3
        or frames.shape[1] != 400
        or frames.shape[2] < 250
        or frames.dtype != np.uint32
        or len(frames) != len(metadata)
        or times.shape != (len(frames),)
        or not np.isfinite(times).all()
        or not np.all(times[1:] > times[:-1])
    ):
        raise ValueError("invalid Corel crop or timestamps")
    intervals = groups(metadata)
    reference = light(frames[intervals[0][0]])
    # Limit each template to the leaf inside the diamond. A large rectangle
    # can track the hill behind the icon instead when the camera moves.
    if len(heights) != 3 or any(y < 30 or y >= 370 for y in heights):
        raise ValueError("expected three icon centres inside the crop")
    icons = [reference[y - 14 : y + 15, x - 14 : x + 15].copy() for x, y in zip(stems(reference), heights, strict=True)]
    if any(icon.shape != (29, 29) or icon.std() < 1 for icon in icons):
        raise ValueError("invalid reference icons")
    positions, scores = [], []
    for i, packed in enumerate(frames):
        frame = light(packed)
        try:
            xs = stems(frame)
        except ValueError as exc:
            raise ValueError(f"picture {i}: {exc}") from exc
        if xs[0] < 18 or xs[-1] + 18 >= frame.shape[1]:
            raise ValueError(f"picture {i}: incomplete icon search area")
        positions.append(xs)
        row = []
        for marker, (x, y, icon) in enumerate(zip(xs, heights, icons, strict=True), 1):
            matches = cv2.matchTemplate(frame[y - 30 : y + 31, x - 18 : x + 19], icon, cv2.TM_CCOEFF_NORMED)
            _, score, _, (dx, dy) = cv2.minMaxLoc(matches)
            row.append(score)
            if gold_right:
                check_leaf(packed, x + dx - 4, y + dy - 16, marker == 3, i, marker)
        scores.append(row)
    positions = np.array(positions)
    scores = np.array(scores)
    errors = []
    for start, end in intervals:
        expected = np.linspace(positions[start], positions[end], end - start + 1)
        errors.extend(abs(positions[start + 1 : end] - expected[1:-1]))
    return positions, scores, np.array(errors)


def report(path, heights, gold_right=False):
    with np.load(path, allow_pickle=False) as data:
        metadata = data["metadata"]
        positions, scores, errors = measure(data["frames"], metadata, data["t"], heights, gold_right)
    rates = metadata[:, 1] & 1023
    changes = np.flatnonzero(rates[1:] != rates[:-1]) + 1
    print(f"{path}: {len(rates)} pictures, rates {rates[np.r_[0, changes]].tolist()}, switches {changes.tolist()}")
    i, marker = np.unravel_index(scores.argmin(), scores.shape)
    print(f"  minimum icon correlation {scores.min():.3f} at picture {i}, pickup {marker + 1} from left")
    print(f"  largest step {abs(np.diff(positions, axis=0)).max()} px")
    if gold_right:
        print("  two neutral leaves followed by one gold leaf in every picture")
    print(f"  {errors.size} generated stem positions, mean error {errors.mean():.3f} px, worst {errors.max():.3f} px")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("clips", nargs="+", type=Path)
    parser.add_argument("--rows", type=int, nargs=3, default=[96, 113, 133], help="initial icon centres from left")
    parser.add_argument(
        "--gold-right", action="store_true", help="require two neutral leaves and a gold one on the right"
    )
    args = parser.parse_args()
    cv2.setNumThreads(1)
    for clip in args.clips:
        report(clip, args.rows, args.gold_right)
