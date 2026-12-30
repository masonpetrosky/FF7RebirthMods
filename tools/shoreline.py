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
import numpy as np
import water_motion as water


def measure(folder, name, crop, every, patches):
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
        or Path(raw).stat().st_size != size * 10
        or len(times) != 10
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"{name}: expected ten complete frames of the fixed 4K HDR view")
    frames = np.memmap(raw, dtype="<u4", mode="r", shape=(10, height, width))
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


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: shoreline.py CAPTURE_FOLDER")
    root = Path(sys.argv[1])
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
