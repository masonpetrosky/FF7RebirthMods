"""Faces (or any spots) through an orbit_session.py recording: how blotched each is in each state while the camera turns.

    orbit_faces.py ORBIT_DIR --anchor FRAME:X:Y [--anchor ...] [--frames A-B] [--size PX] [--sheet OUT.png]

ORBIT_DIR holds orbit_session.py's <state>.raw files (float16 scRGB, 3840 x 2160). Each anchor is a spot (a face's
centre, full-resolution pixels) in one frame of the first state, followed from frame to frame on the first state (phase
correlation of a WINDOW px box round it at half size: the whole picture's would follow what the orbit holds still, the
player and the overlay) and taken where it went in every state, which all follow the same scripted mouse turn. Per
anchor, state and frame: the spot's band-pass energy, the mean of |gauss(2 px) -
gauss(12 px)| of PQ luminance over a SIZE box (features 4-25 px at 4K, the size of the faces' blotches; a face's own
features add the same to every state), and its bright spots' energy, the mean of max(0, luminance - its 9 px median -
0.01) in PQ (the blotches are brighter spots; a face's features are mostly darker ones, so this one tells a blotched
face from a smooth one under different light too), then per anchor and state their means over the frames and the
ratio of each state to the last state named in the folder's order (orbit_session's switched state is the middle one:
0-base, 1-<name>-on, 2-base). Both measure the face's own features too, so they compare states within one recording.
Across recordings (two builds, two sessions) use the third, the flicker: per frame, the mean of |gauss(1 px) -
gauss(12 px)| of the PQ luminance's change from the frame before, aligned on the spot (phase correlation). A face's
features cancel, and so do the game's motion blur and the background's parallax, which change little from one frame to
the next; the turn's blotches, which reshuffle every frame, do not (the A/A pair of base states gives its floor). A
comparison with the still frame after the turn does not work: the blur and the parallax are as large as the blotches.
With --sheet: a sheet of the crops, a row per state, a column per frame (shown at twice their size), for the eye
(brightness only: the blotches are brighter spots).
"""

import argparse
import glob
import os
import sys
from typing import Any

import shared_python  # noqa: F401

# isort: split
import numpy as np
from PIL import Image
from scipy import ndimage

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from noise_session import frames_of, pq, to_sdr


def luminance_pq(rgb) -> Any:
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


def main():  # noqa: C901
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("--anchor", action="append", required=True, help="FRAME:X:Y in the first state")
    parser.add_argument("--frames", default="0-31")
    parser.add_argument("--size", type=int, default=160)
    parser.add_argument("--window", type=int, default=768)
    parser.add_argument("--sheet")
    args = parser.parse_args()
    first, last = map(int, args.frames.split("-"))
    states = sorted(os.path.splitext(os.path.basename(p))[0] for p in glob.glob(os.path.join(args.folder, "*.raw")))
    if len(states) < 2:
        sys.exit("need two states or more")
    anchors = []
    for a in args.anchor:
        f, x, y = map(int, a.split(":"))
        anchors.append((f, x, y))
    # Each anchor followed through the first state: forward and back from its frame, a window round it correlated
    # between neighbouring frames at half size.
    pictures = []
    for i, rgb in enumerate(frames_of(os.path.join(args.folder, states[0] + ".raw"))):
        if i > max([last] + [f for f, _, _ in anchors]):  # an anchor's frame may be past the frames measured
            break
        pictures.append(luminance_pq(rgb)[::2, ::2])
    hw = args.window // 4  # half the window, half-size pixels

    def window(picture, cx, cy, hw=hw):
        h, w = picture.shape
        x0, y0 = min(max(cx // 2 - hw, 0), w - 2 * hw), min(max(cy // 2 - hw, 0), h - 2 * hw)
        box = picture[y0 : y0 + 2 * hw, x0 : x0 + 2 * hw]
        return box - box.mean()

    places = []  # per anchor: frame -> (x, y), full resolution
    for f, ax, ay in anchors:
        at = {f: (ax, ay)}
        for step in (1, -1):
            i = f
            while 0 <= i + step < len(pictures):
                x_at, y_at = at[i]
                dx, dy = shift_between(window(pictures[i], x_at, y_at), window(pictures[i + step], x_at, y_at))
                at[i + step] = (x_at + 2 * dx, y_at + 2 * dy)
                i += step
        places.append(at)
        print(
            f"anchor {f}:{ax}:{ay} followed: "
            + " ".join(f"{i}:{at[i][0]},{at[i][1]}" for i in sorted(at) if first <= i <= last)
        )
    half = args.size // 2
    pad = 24
    energy = {}  # (anchor, state) -> per frame
    bright = {}
    crops = {}
    boxes = {}  # (anchor, state, frame) -> the spot's PQ luminance with pad px round it, for the flicker
    # The states follow the same scripted turn, but one may run a frame or so ahead of another: in each state after the
    # first, each spot is found again in every frame, by a window twice the size correlated with the first state's
    # same frame (session 78: the switched state's turn ran most of a frame late, its crops half off the faces).
    offsets = {}  # (anchor, state) -> per frame: the spot's (dx, dy) from the first state, full resolution
    for s in states:
        for i, rgb in enumerate(frames_of(os.path.join(args.folder, s + ".raw"))):
            if i < first - 1:
                continue
            if i > last:
                break
            lum: Any = None
            for k in range(len(anchors)):
                if i not in places[k]:
                    continue
                px, py = places[k][i]
                if s != states[0]:
                    if lum is None:
                        lum = luminance_pq(rgb)
                    dx, dy = shift_between(window(pictures[i], px, py, 2 * hw), window(lum[::2, ::2], px, py, 2 * hw))
                    if abs(dx) > hw or abs(dy) > hw:  # lost (the spot behind something): no measure this frame
                        continue
                    px, py = px + 2 * dx, py + 2 * dy
                    offsets.setdefault((k, s), {})[i] = (2 * dx, 2 * dy)
                x0, y0 = px - half, py - half
                if x0 < 0 or y0 < 0 or x0 + args.size > rgb.shape[1] or y0 + args.size > rgb.shape[0]:
                    continue
                if lum is None:
                    lum = luminance_pq(rgb)
                if (
                    y0 >= pad
                    and x0 >= pad
                    and y0 + args.size + pad <= lum.shape[0]
                    and x0 + args.size + pad <= lum.shape[1]
                ):
                    boxes[(k, s, i)] = lum[y0 - pad : y0 + args.size + pad, x0 - pad : x0 + args.size + pad]
                if i < first:
                    continue
                box = lum[max(0, y0 - pad) : y0 + args.size + pad, max(0, x0 - pad) : x0 + args.size + pad]
                band = np.abs(ndimage.gaussian_filter(box, 2) - ndimage.gaussian_filter(box, 12))
                oy, ox = y0 - max(0, y0 - pad), x0 - max(0, x0 - pad)
                inner = box[oy : oy + args.size, ox : ox + args.size]
                spots = np.maximum(inner - ndimage.median_filter(inner, 9) - 0.01, 0)
                energy.setdefault((k, s), {})[i] = float(band[oy : oy + args.size, ox : ox + args.size].mean())
                bright.setdefault((k, s), {})[i] = float(spots.mean())
                crops[(k, s, i)] = to_sdr(rgb[y0 : y0 + args.size, x0 : x0 + args.size])
    for k, a in enumerate(args.anchor):
        frames = sorted(set.intersection(*(set(energy.get((k, s), {})) for s in states)))
        if not frames:
            print(f"anchor {a}: out of the picture in every frame")
            continue
        means = {s: np.mean([energy[(k, s)][i] for i in frames]) for s in states}
        spots = {s: np.mean([bright[(k, s)][i] for i in frames]) for s in states}
        ref = states[1] if len(states) == 3 else states[-1]
        print(
            f"anchor {a}, frames {frames[0]}-{frames[-1]} ({len(frames)}): band-pass energy "
            + ", ".join(f"{s} {means[s]:.5f}" for s in states)
            + "; over "
            + ref
            + ": "
            + ", ".join(f"{s} {means[s] / max(means[ref], 1e-9):.2f}" for s in states if s != ref)
        )
        print(
            "  bright spots' energy "
            + ", ".join(f"{s} {spots[s]:.6f}" for s in states)
            + "; over "
            + ref
            + ": "
            + ", ".join(f"{s} {spots[s] / max(spots[ref], 1e-9):.2f}" for s in states if s != ref)
        )
        for s in states[1:]:
            off = offsets.get((k, s), {})
            if off:
                print(
                    f"  {s} found again {len(off)} frames, its turn off the first state's by: "
                    + " ".join(f"{i}:{off[i][0]:+d},{off[i][1]:+d}" for i in sorted(off) if first <= i <= last)
                )
        moved = {}  # state -> per frame: the flicker
        for s in states:
            for i in frames:
                box, ref_box = boxes.get((k, s, i)), boxes.get((k, s, i - 1))
                if box is None or ref_box is None:
                    continue
                dx, dy = shift_between(ref_box - ref_box.mean(), box - box.mean())
                if abs(dx) > pad or abs(dy) > pad:
                    continue
                inner = box[pad : pad + args.size, pad : pad + args.size]
                was = ref_box[pad - dy : pad - dy + args.size, pad - dx : pad - dx + args.size]
                d = inner - was
                band = ndimage.gaussian_filter(d, 1, mode="nearest") - ndimage.gaussian_filter(d, 12, mode="nearest")
                moved.setdefault(s, {})[i] = float(np.abs(band).mean())
        if moved:
            print(
                "  flicker: "
                + ", ".join(
                    f"{s} {np.mean(list(moved[s].values())):.5f} ({len(moved[s])} frames)" for s in states if s in moved
                )
            )
        print(
            "  per frame "
            + ref
            + "-relative: "
            + " | ".join(
                f"{i}: "
                + " ".join(f"{energy[(k, s)][i] / max(energy[(k, ref)][i], 1e-9):.2f}" for s in states if s != ref)
                for i in frames
            )
        )
    if args.sheet:
        rows = []
        for k in range(len(anchors)):
            frames = sorted(i for (kk, s, i) in crops if kk == k and s == states[0])
            frames = [i for i in frames if all((k, s, i) in crops for s in states)][:10]
            for s in states:
                if frames:
                    rows.append(
                        np.concatenate(
                            [
                                np.asarray(
                                    Image.fromarray(crops[(k, s, i)]).resize(
                                        (args.size * 2, args.size * 2), Image.Resampling.NEAREST
                                    )
                                )
                                for i in frames
                            ],
                            1,
                        )
                    )
        if rows:
            width = max(r.shape[1] for r in rows)
            rows = [np.pad(r, ((0, 4), (0, width - r.shape[1]), (0, 0))) for r in rows]
            Image.fromarray(np.concatenate(rows, 0)).save(args.sheet)


if __name__ == "__main__":
    main()
