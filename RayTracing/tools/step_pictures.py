"""Whether a capture sequence's steps change the picture: each step's frame against the steps that change nothing.

    step_pictures.py <session folder> --base base,base_again,base_end [--out <folder>] [step ...]

Reads the frame capturer's HDR10 frames (<step>.raw, R10G10B10A2 PQ, 3840 x 2160; src/gpu/frame_capture.hpp) and compares
them in PQ code values (10 bits, the HDR10 signal, about perceptually even; the largest channel). A pixel differs
when it is more than 16 codes off every base frame while the base frames agree there within 8 (what moves on its own,
people and RR's noise, is left out). The floor: each base frame against the others the same way (session 88: 0.9-3.2%
of the pixels). Prints each step's share of differing pixels, how many of them are brighter and the median shift; with
--out, a half-size difference picture a step (white 64 codes or more, dark grey what moved between the base frames).
Session 88's skips: SSR, AO, the sun's projection and the lamps' maps 0.2-0.8% (no change), the sun's atlas 21%.
"""
import argparse
import os

import numpy as np
from PIL import Image

W, H = 3840, 2160
parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
parser.add_argument("folder")
parser.add_argument("--base", required=True)
parser.add_argument("--out")
parser.add_argument("steps", nargs="*")
args = parser.parse_args()


def load(name):
    v = np.fromfile(os.path.join(args.folder, name + ".raw"), np.uint32)[:W * H].reshape(H, W)
    return np.stack([(v & 1023), (v >> 10) & 1023, (v >> 20) & 1023], -1).astype(np.int16)


def differs(frame, bases):
    """The pixels where `frame` is more than 16 codes off every one of `bases` and they agree within 8."""
    steady = np.ones((H, W), bool)
    for i in range(len(bases)):
        for j in range(i + 1, len(bases)):
            steady &= np.abs(bases[i] - bases[j]).max(-1) <= 8
    d = np.min([np.abs(frame - b).max(-1) for b in bases], 0)
    return (d > 16) & steady, d, steady


base_names = args.base.split(",")
bases = [load(n) for n in base_names]
if len(bases) >= 3:
    for i, name in enumerate(base_names):
        mask, _, _ = differs(bases[i], [b for j, b in enumerate(bases) if j != i])
        print(f"floor: {name} against the other base frames differs on {100 * mask.mean():.3f}% of the pixels")
steps = args.steps or sorted(f[:-4] for f in os.listdir(args.folder) if f.endswith(".raw") and f[:-4] not in base_names)
if args.out:
    os.makedirs(args.out, exist_ok=True)
for name in steps:
    frame = load(name)
    mask, d, steady = differs(frame, bases)
    shift = (frame.astype(np.float32) - np.mean(bases, 0)).mean(-1)[mask]
    print(f"{name:22s} differs on {100 * mask.mean():.3f}% of the pixels; brighter on "
          f"{100 * (shift > 0).mean() if shift.size else 0:.0f}% of them, the median shift "
          f"{np.median(shift) if shift.size else 0:+.0f} codes")
    if args.out:
        img = np.clip(d * 4, 0, 255).astype(np.uint8)
        img[~steady] = 40
        Image.fromarray(img).resize((W // 2, H // 2), Image.Resampling.BOX).save(os.path.join(args.out, name + "_diff.png"))
