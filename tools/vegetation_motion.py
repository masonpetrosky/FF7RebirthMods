"""Score two palm regions in the Costa wind route. See RayTracing/docs/lighting-tests.md.

Changes include real wind and disocclusion. Compare detail alongside change to catch
blur. Scores are in 8-bit BT.2020 PQ luma codes, independent of the cabin SDR test.
"""

import argparse
import sys
from pathlib import Path

import shared_python  # noqa: F401

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "RayTracing" / "tools"))

# isort: split
import cv2
import film
import moving_grain
import numpy as np

FRONDS = (792, 72, 552, 432)
CROWN = (0, 30, 480, 630)
CROP = [240, 0, 1680, 720]


def pq_luma(packed):
    """BT.2020 non-constant luminance weights rounded to multiples of 1/1024."""
    red = packed & 1023
    green = (packed >> 10) & 1023
    blue = (packed >> 20) & 1023
    return np.minimum((red * 269 + green * 694 + blue * 61 + 2048) // 4096, 255).astype(np.uint8)


def frames(folder, step):
    meta, raw, size, times = film.load(folder, step)
    ticks = np.array([t for t, _ in times])
    if (
        meta["crop"] != CROP
        or (meta["width"], meta["height"]) != (1440, 720)
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["scale"] != 1
        or meta["every"] != 3
        or meta["frames"] != 96
        or len(times) != 96
        or size != 1440 * 720 * 4
        or Path(raw).stat().st_size != 96 * size
        or any(film.cuts_of(folder, step))
        or meta["qpc_frequency"] <= 0
        or np.any(np.diff(ticks) <= 0)
    ):
        raise ValueError(f"{folder}: expected the complete 96-frame Costa HDR wind crop with no cuts")
    data = np.memmap(raw, mode="r", dtype="<u4", shape=(96, 720, 1440))
    for i, picture in enumerate(data):
        yield i, (ticks[i] - ticks[0]) / meta["qpc_frequency"], pq_luma(picture)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    parser.add_argument("--steps", nargs="+", default=["wind"])
    args = parser.parse_args()
    cv2.setNumThreads(2)
    for folder in args.folders:
        for step in args.steps:
            report(folder, step)


def report(folder, step):
    rows = list(moving_grain.measure(frames(folder, step), FRONDS, wall=CROWN))
    print(f"{folder}/{step}  {rows[-1]['seconds']:.3f} s across {len(rows)} intervals")
    for label, prefix in (("fronds", ""), ("crown", "wall_")):
        median, tail = np.percentile([r[prefix + "change"] for r in rows], [50, 95])
        detail = np.median([r[prefix + "detail"] for r in rows])
        print(f"  {label}: change median {median:.3f}, p95 {tail:.3f}, median detail {detail:.3f}")
    worst = max(rows, key=lambda r: r["peak"])
    print(f"  Check frame {worst['frame']} near crop pixel {worst['x']},{worst['y']}")


if __name__ == "__main__":
    main()
