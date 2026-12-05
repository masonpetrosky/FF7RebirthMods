"""Faces (or any spots) through an orbit_session.py recording: how blotched each is in each state while the camera turns.

    orbit_faces.py ORBIT_DIR --anchor FRAME:X:Y [--anchor ...] [--frames A-B] [--size PX] [--sheet OUT.png]

ORBIT_DIR holds orbit_session.py's <state>.raw files (float16 scRGB, 3840 x 2160). Each anchor is a spot (a face's
centre, full-resolution pixels) in one frame of the first state; the turn's shift from frame to frame is measured on
the first state (phase correlation of the whole picture, a quarter size) and applied to every state, which all follow
the same scripted mouse turn. Per anchor, state and frame: the spot's band-pass energy, the mean of |gauss(2 px) -
gauss(12 px)| of PQ luminance over a SIZE box (features 4-25 px at 4K, the size of the faces' blotches; a face's own
features add the same to every state), then per anchor and state its mean over the frames and the ratio of each state
to the last state named in the folder's order (orbit_session's switched state is the middle one: 0-base, 1-<name>-on,
2-base). With --sheet: a sheet of the crops, a row per state, a column per frame (shown at twice their size), for the
eye (brightness only: the blotches are brighter spots).
"""
import argparse
import glob
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from noise_session import frames_of, pq, to_sdr  # noqa: E402


def luminance_pq(rgb):
    return pq((0.2627 * rgb[..., 0] + 0.678 * rgb[..., 1] + 0.0593 * rgb[..., 2]) * 80.0).astype(np.float32)


def shift_between(a, b):
    """The (dx, dy) that moves picture a onto picture b (phase correlation, whole pixels)."""
    fa, fb = np.fft.rfft2(a), np.fft.rfft2(b)
    r = fa.conj() * fb
    r /= np.maximum(np.abs(r), 1e-9)
    c = np.fft.irfft2(r, s=a.shape)
    y, x = np.unravel_index(np.argmax(c), c.shape)
    if y > a.shape[0] // 2:
        y -= a.shape[0]
    if x > a.shape[1] // 2:
        x -= a.shape[1]
    return x, y


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("--anchor", action="append", required=True, help="FRAME:X:Y in the first state")
    parser.add_argument("--frames", default="0-31")
    parser.add_argument("--size", type=int, default=160)
    parser.add_argument("--sheet")
    args = parser.parse_args()
    first, last = map(int, args.frames.split("-"))
    states = sorted(os.path.splitext(os.path.basename(p))[0] for p in glob.glob(os.path.join(args.folder, "*.raw")))
    if len(states) < 2:
        sys.exit("need two states or more")
    # The turn: each frame's shift from the one before, on the first state at a quarter size.
    small = []
    for i, rgb in enumerate(frames_of(os.path.join(args.folder, states[0] + ".raw"))):
        if i > last:
            break
        y = luminance_pq(rgb)[::4, ::4]
        small.append(y - y.mean())
    offsets = [(0, 0)]
    for i in range(1, len(small)):
        dx, dy = shift_between(small[i - 1], small[i])
        offsets.append((offsets[-1][0] + 4 * dx, offsets[-1][1] + 4 * dy))
    print("the turn: frame-to-frame shift (full resolution px):",
          " ".join(f"{offsets[i][0] - offsets[i - 1][0]:+d}" for i in range(1, len(offsets))))
    anchors = []
    for a in args.anchor:
        f, x, y = map(int, a.split(":"))
        anchors.append((f, x, y))
    half = args.size // 2
    energy = {}  # (anchor, state) -> per frame
    crops = {}
    for s in states:
        for i, rgb in enumerate(frames_of(os.path.join(args.folder, s + ".raw"))):
            if i < first:
                continue
            if i > last or i >= len(offsets):
                break
            y = None
            for k, (f, ax, ay) in enumerate(anchors):
                x0 = ax + offsets[i][0] - offsets[f][0] - half
                y0 = ay + offsets[i][1] - offsets[f][1] - half
                if x0 < 0 or y0 < 0 or x0 + args.size > rgb.shape[1] or y0 + args.size > rgb.shape[0]:
                    continue
                if y is None:
                    y = luminance_pq(rgb)
                pad = 24
                box = y[max(0, y0 - pad):y0 + args.size + pad, max(0, x0 - pad):x0 + args.size + pad]
                band = np.abs(ndimage.gaussian_filter(box, 2) - ndimage.gaussian_filter(box, 12))
                oy, ox = y0 - max(0, y0 - pad), x0 - max(0, x0 - pad)
                energy.setdefault((k, s), {})[i] = float(band[oy:oy + args.size, ox:ox + args.size].mean())
                crops[(k, s, i)] = to_sdr(rgb[y0:y0 + args.size, x0:x0 + args.size])
    for k, a in enumerate(args.anchor):
        frames = sorted(set.intersection(*(set(energy.get((k, s), {})) for s in states)))
        if not frames:
            print(f"anchor {a}: out of the picture in every frame")
            continue
        means = {s: np.mean([energy[(k, s)][i] for i in frames]) for s in states}
        ref = states[1] if len(states) == 3 else states[-1]
        print(f"anchor {a}, frames {frames[0]}-{frames[-1]} ({len(frames)}): band-pass energy " +
              ", ".join(f"{s} {means[s]:.5f}" for s in states) +
              "; over " + ref + ": " + ", ".join(f"{s} {means[s] / max(means[ref], 1e-9):.2f}" for s in states if s != ref))
        print("  per frame " + ref + "-relative: " + " | ".join(
            f"{i}: " + " ".join(f"{energy[(k, s)][i] / max(energy[(k, ref)][i], 1e-9):.2f}" for s in states if s != ref)
            for i in frames))
    if args.sheet:
        rows = []
        for k in range(len(anchors)):
            frames = sorted(i for (kk, s, i) in crops if kk == k and s == states[0])
            frames = [i for i in frames if all((k, s, i) in crops for s in states)][:10]
            for s in states:
                if frames:
                    rows.append(np.concatenate([np.asarray(Image.fromarray(crops[(k, s, i)]).resize(
                        (args.size * 2, args.size * 2), Image.NEAREST)) for i in frames], 1))
        if rows:
            width = max(r.shape[1] for r in rows)
            rows = [np.pad(r, ((0, 4), (0, width - r.shape[1]), (0, 0))) for r in rows]
            Image.fromarray(np.concatenate(rows, 0)).save(args.sheet)


if __name__ == "__main__":
    main()
