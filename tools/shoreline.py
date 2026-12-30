"""Score the Costa del Sol fixed-camera HDR controls described in lighting-tests.md.

Run with the analysis Python and a folder from the Chapter 7 beach route.
The patch coordinates are specific to that framing. Check the crops
before interpreting a new take. Reflection controls share the same wave
within each sequence. The two sequences can have different wave phases.
"""

import sys
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
import water_motion as water


def load_frames(folder, name, crop, every, count):
    meta, raw, size, times = water.film.load(folder, name)
    x, y, right, bottom = crop
    width, height = right - x, bottom - y
    if (
        meta["crop"] != crop
        or meta["scale"] != 1
        or meta["every"] != every
        or meta["color_space"] != "hdr10_pq"
        or meta["dxgi_format"] != 24
        or meta["cuts"]
        or size != width * height * 4
        or Path(raw).stat().st_size != size * count
        or len(times) != count
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"{name}: expected {count} complete frames of the fixed 4K HDR view")
    return np.memmap(raw, dtype="<u4", mode="r", shape=(count, height, width))


def measure(folder, name, crop, every, patches):
    frames = load_frames(folder, name, crop, every, 10)
    values = []
    for left, top, end, base in patches:
        v = np.array([water.brightness(frame[top:base, left:end]).mean() for frame in frames])
        values.append(v)
    return np.stack(values)


def report(folder, names, crop, every, patches):
    print("              dry sand    wash     water   largest step (stops)")
    for name in names:
        steps = measure(folder, name, crop, every, patches)
        levels = 2 ** steps.mean(axis=1) - 0.05
        print(f"{name:12} " + " ".join(f"{n:8.2f}" for n in levels) + f"    {np.abs(np.diff(steps)).max():.4f}")


def shoreline_contrast(folder):
    """Measure the brightest local transitions including the wave, not just its previous location."""
    rows = np.arange(155, 360)
    columns = np.round(625 - 1.2 * rows).astype(int)[:, None] + np.arange(-100, 101)
    print("Median strongest horizontal contrast over eight pixels (stops), 205 rows")
    for suffix in ("old", "repeat", "fade", "again", "rtold", "rtnew"):
        frames = load_frames(folder, "line" + suffix, [1450, 380, 2800, 940], 1, 12)
        rgb = np.mean(
            [water.frame_capture.decode_frame_to_scrgb(frame, 1350, 560, 24, "hdr10_pq") for frame in frames[4:]],
            axis=0,
        )
        luminance = rgb @ np.float32([17.008, 57.216, 5.776])
        log_blue_red = np.log2(np.maximum(rgb[:, :, 2], 1e-5) / np.maximum(rgb[:, :, 0], 1e-5))
        values = []
        for image in (np.log2(np.maximum(0, luminance) + 0.05), log_blue_red):
            band = cv2.GaussianBlur(image, (9, 9), 2)[rows[:, None], columns]
            contrast = np.abs(band[:, 8:] - band[:, :-8])
            values.append(np.median(contrast.max(axis=1)))
        print(f"{suffix:8} luminance {values[0]:.4f}   blue/red {values[1]:.4f}")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: shoreline.py CAPTURE_FOLDER (original controls or fade trial)")
    root = Path(sys.argv[1])
    if (root / "lineold.json").is_file():
        shoreline_contrast(root)
        sys.exit(0)
    print("Frozen shore, geometric mean nits")
    report(
        root,
        ("native", "native2", "rtplain", "rton", "trace"),
        [100, 360, 1750, 1260],
        1,
        [(120, 300, 340, 480), (1090, 540, 1150, 640), (1310, 370, 1500, 480)],
    )
    print("Second freeze, geometric mean nits")
    report(
        root,
        ("flive", "fagain", "fdark", "fsupport", "foff", "frt"),
        [140, 390, 1600, 1095],
        2,
        [(80, 270, 300, 450), (590, 470, 710, 550), (1070, 350, 1340, 580)],
    )
