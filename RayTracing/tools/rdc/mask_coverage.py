"""Compare saved BC4 cutouts at the ray mask mip and the full texture.

Run with the analysis Python on e.g. captures/guided-rt/street-masks.
Fractions count texture samples, not visible foliage or pixels. No filtering,
wind, UV deformation or hardware BC4 rounding is simulated. "extra40" is
the sensitivity to a 0.40 cutoff at the same mip, not a proposed ray fix.
"""

import argparse
import csv
import json
import sys
from pathlib import Path

import bc4
import numpy as np

SIDE = 512


def level(width, height, mips):
    if min(width, height, mips) < 1:
        raise ValueError("invalid mask dimensions or mip count")
    mip = 0
    while mip + 1 < mips and max(width, height) > SIDE:
        mip += 1
        width, height = max(width // 2, 1), max(height // 2, 1)
    return width, height, mip


def compare(full, mip):
    """Sample the selected mask at each full-resolution texel centre as MaskAt does."""

    def indices(n, size):
        return (2 * np.arange(n) + 1) * size // (2 * n)

    h, w = full.shape
    mask = mip[:SIDE, :SIDE]
    y, x = mask.shape
    sampled = mask[np.ix_(indices(h, y), indices(w, x))]
    source = full >= 128
    kept = sampled >= 128
    return {
        "full50": source.mean(),
        "ray50": kept.mean(),
        "lost": (source & ~kept).mean(),
        "added": (~source & kept).mean(),
        "extra40": ((sampled >= 102) & ~kept).mean(),
        "near50": ((sampled >= 122) & (sampled <= 133)).mean(),
    }


def measure(path):
    info = json.loads(path.read_text())
    if info["format"] != "BC4_UNORM" or info["depth"] != 1 or info["arraysize"] != 1:
        raise ValueError(f"{path}: expected a single BC4_UNORM mask")
    w, h = info["width"], info["height"]
    mw, mh, mip = level(w, h, info["mips"])

    def read(index, width, height):
        data = path.with_name(f"{path.stem}_mip{index}.bin").read_bytes()
        if len(data) != ((width + 3) // 4) * ((height + 3) // 4) * 8:
            raise ValueError(f"{path}: incorrect mip {index} byte count")
        return bc4.decode(data, width, height)

    full = read(0, w, h)
    stats = compare(full, read(mip, mw, mh) if mip else full)
    return {"texture": path.stem, "width": w, "height": h, "mip": mip, **stats}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    args = parser.parse_args()
    paths = sorted(p for p in args.folder.glob("tex*.json") if p.stem[3:].isdigit())
    if not paths:
        parser.error("no saved mask textures")
    rows = [measure(p) for p in paths]
    writer = csv.DictWriter(sys.stdout, fieldnames=list(rows[0]), lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)


if __name__ == "__main__":
    main()
