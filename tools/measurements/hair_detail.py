"""Compare held HDR hair against eight opacity cuts of the same pose. See VegetationAndHairFix/docs/layered-hair.md.

    python tools/measurements/hair_detail.py FOLDER before after --box X0,Y0,X1,Y1

Use full display coordinates with exclusive right and bottom bounds. Optional mask: a grayscale PNG of the box,
white inside the hair. All samples must show the same frozen view with settled exposure and the same lighting.
The cuts are named cut5, cut15, ... cut75. Each cut contributes equally in linear light. Errors and flicker
are in PQ x 10000. Contrast is relative to the reference. High contrast alone can indicate grain.
"""

import argparse
import csv
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "RayTracing" / "tools"))

# isort: split
import cv2
import film
import numpy as np
from PIL import Image


def samples(folder, name, box, every=None):
    """Return linear luminance in nits from the last settled frames of a full-resolution film."""
    meta, raw, size, times = film.load(folder, name)
    x, y, right, bottom = meta["crop"]
    n = meta["frames"]
    if (
        meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["bytes_per_pixel"] != 4
        or meta["scale"] != 1
        or meta["every"] < 1
        or (every is not None and meta["every"] != every)
        or (right - x, bottom - y) != (meta["width"], meta["height"])
        or n < 3
        or len(times) != n
        or Path(raw).stat().st_size != n * size
        or any(film.cuts_of(folder, name))
        or meta["cuts"]
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"{name} needs a complete, uncut HDR10 film at the same scale and cadence")
    left, top, r, b = box
    if not (x <= left < r <= right and y <= top < b <= bottom):
        raise ValueError(f"{name} does not cover the box {box}")
    rect = left - x, top - y, r - x, b - y
    frames = []
    for i in range(max(0, n - 14), n):
        rgb = film.frame(meta, raw, size, i, rect)
        # film.frame gives linear scRGB with 80 nits per unit.
        luma = (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80
        frames.append(np.maximum(luma, 0))
    return np.stack(frames), meta["every"]


def blur(image, sigma):
    return cv2.GaussianBlur(image, (0, 0), sigma)


def measure(reference, frames, mask):
    """Measure brightness, structure at two scales and temporal changes inside the same region."""
    if mask.shape != reference.shape or not mask.any():
        raise ValueError("expected a nonempty mask the size of the box")

    def rms(image):
        return np.sqrt(np.mean(np.square(image[mask])))

    def error(image):
        return np.mean(np.abs(image[mask]))

    def contrast(image, target):
        scale = rms(target)
        return rms(image) / scale if scale > 1e-4 else None

    ref = film.pq_encode(reference) * 10000
    avg = film.pq_encode(frames.mean(axis=0)) * 10000
    delta = avg - ref
    fine = avg - blur(avg, 1.1)
    ref_fine = ref - blur(ref, 1.1)
    locks = blur(avg, 1.1) - blur(avg, 4)
    ref_locks = blur(ref, 1.1) - blur(ref, 4)
    # Subtract the local brightness shift. Keep this separate from the absolute error.
    detail = delta - blur(delta, 12)
    # A steady change is not flicker. Measure the second difference after averaging over a small patch.
    smoothed = np.stack([blur(frame, 3) for frame in film.pq_encode(frames) * 10000])
    flicker = np.mean(np.abs(np.diff(smoothed, n=2, axis=0)[:, mask]))
    return {
        "error": error(delta),
        "detail_error": error(detail),
        "lock_error": error(locks - ref_locks),
        "fine_error": error(fine - ref_fine),
        "lock_contrast": contrast(locks, ref_locks),
        "fine_contrast": contrast(fine, ref_fine),
        "flicker": flicker,
    }


def compare(folder, box, prefix, names, mask):
    every = None
    cuts = []
    for level in range(5, 80, 10):
        frames, every = samples(folder, f"{prefix}{level}", box, every)
        cuts.append(frames.mean(axis=0))
    reference = np.mean(cuts, axis=0)
    for name in names:
        frames, _ = samples(folder, name, box, every)
        yield {"step": name, "pixels": int(mask.sum()), **measure(reference, frames, mask)}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("steps", nargs="+")
    parser.add_argument("--box", required=True)
    parser.add_argument("--mask", type=Path)
    parser.add_argument("--prefix", default="cut", help="filename prefix of the opacity cuts")
    args = parser.parse_args()
    try:
        x, y, r, b = map(int, args.box.split(","))
        if not (0 <= x < r and 0 <= y < b):
            raise ValueError("expected X0,Y0,X1,Y1 with positive area")
        if args.mask:
            with Image.open(args.mask) as image:
                mask = np.asarray(image.convert("L")) >= 128
        else:
            mask = np.ones((b - y, r - x), dtype=bool)
        rows = list(compare(args.folder, (x, y, r, b), args.prefix, args.steps, mask))
    except (ValueError, KeyError, OSError) as exc:
        parser.error(str(exc))
    writer = csv.DictWriter(sys.stdout, fieldnames=rows[0], lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)


if __name__ == "__main__":
    main()
