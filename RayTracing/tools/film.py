"""A film of the frame capturer (a step with every=N,scale=N: src/frame_capture.hpp) looked through:
film.py FOLDER STEP                       its length, and where the picture's brightness jumps (lighting that pops)
film.py FOLDER STEP --frames 12,40-44     those frames as <step>_fNNNN.png (SDR: white 203 nits, as frame_capture.py)
film.py FOLDER STEP --at 21:50:03:120     the frames around that local time (as ReShade.log writes it)
film.py FOLDER STEP --sheet FIRST:LAST:STEP [--columns 6]   a contact sheet <step>_sheet.png, each frame a quarter size
film.py FOLDER STEP --specks X0,Y0,X1,Y1 [--range FIRST:LAST | --during ROUTE.json:N[:SKIP[:UNTIL]]]
                    [--speck 0.05] [--mask PNG]
                                          sparkle in that box, frame by frame (--during: the frames of step N, from 0,
                                          of the route_session.py run that filmed it, without the step's first 0.4 s
                                          or SKIP seconds, and only up to UNTIL seconds into it; --mask: only on the
                                          picture's pixels that are white in PNG, with how much those pixels change
                                          from frame to frame and how rough they are within a frame)
film.py FOLDER STEP --held-mask PNG [--range | --during] [--white 0.6] [--share 0.9] [--erode 6]
                                          the pixels brighter than --white (PQ) in that share of the frames, less a
                                          rim: from a film of a debug view that paints a part white (glossy_form=3,
                                          the glossy parts held), where the part stays while its bearer runs
film.py FOLDER STEP --squares even|odd [--range | --during] [--speck 0.05] [--square 128] [--rim 24]
                    [--level LO:HI]       a film of the paired test (toggle pt_debug=4096: the characters' glossy
                                          hold shown on the even squares only, 8192: on the odd): the sparkle and
                                          grain in the traced squares less those in the held ones (see below); the
                                          glow lights' (pt_debug=32: on the even squares, 32768: on the odd) the same
                                          way, "held" the squares with them; the characters' glow lights
                                          (pt_debug=65536: off on the even squares, 131072: on the odd), "held" the
                                          squares without them; the glow samples by the cone alone (pt_debug=524288:
                                          on the even squares, 1048576: on the odd), "held" the squares with it
film.py FOLDER STEP --held-part ROUTE.json:N:FROM-TO:WHITE_FROM-WHITE_TO [--white 0.6] [--speck 0.05]
                                          the sparkle and the grain on a part that sways (a blade as its bearer
                                          runs), in the frames FROM to TO seconds into route step N, by the outlines
                                          a debug view gives the part from WHITE_FROM to WHITE_TO (see below)

A pop: a tile of the picture (TILE x TILE kept pixels) whose PQ luminance steps from one level to another between
two frames and stays there: |median of the 3 frames after - median of the 3 before| over POP (in PQ: 0.02 is about a
fifth of a stop in the mid tones), with both sides steadier than half the step. Camera motion changes a tile
gradually or keeps changing it; a light, a shadow or the whole lighting switching changes it once. Printed per
frame with at least --tiles such tiles: the frame, its local time, how many tiles stepped (of the picture's) and how
many up or down, the largest area's box; the frames are then worth a look with --frames. No hue is used anywhere.

A speck (sparkle, as on a blade while its bearer runs): a spot of at most SPECK_PIXELS pixels that is new in its
frame: its PQ luminance is more than --speck above everything within SPECK_REACH pixels of it in the frame before
(what the scene itself shows there, a small lamp, a highlight, a texture's detail, was already there, a little
moved). Printed: specks a frame (mean, median, most) and their pixels, then the frames with the most. A highlight
that slides faster than the reach counts too, so compare films of the same route (the game's own lighting:
--toggles enabled=0), and a box with nothing moving in it should give none. Round a running character the floor
streams past and every lamp on it counts, the same with any lighting: there count on a mask of the part itself
(--held-mask, then --mask, which also gives the part's flicker, the mean and the 99th percentile of its pixels'
step in PQ luminance from one frame to the next, and its grain, each pixel against the mean of the mask's pixels
within 4 of it). That holds for a part that stays where it is in the picture, a standing character's.

The paired test (--squares; reflections.hlsl, ReflectHold, Settings::held_test) needs no mask and no route that
repeats: the picture is cut into squares of --square output pixels from its top left corner (the film's crop and
scale are taken from its .json), the hold is shown on one colour of them and the other stays traced all the way,
so every frame holds both forms on the same part in the same light. Counted in each square less a rim of --rim
pixels (a part that sways carries its history a little way across the squares' edges, which only makes the two
colours more alike): specks per 10,000 pixels a frame over --speck and over twice that, the grain (each pixel
against the mean of the 9 x 9 round it) and the level (nits), for the traced colour, the held colour (even or odd, as
given) and their difference with its standard error over the frames. What is no character's glossy part is the same in both colours
and cancels but for chance: film both colours (4096 and 8192) so that what happens to lie in which also cancels.
--level LO:HI keeps only pixels whose 9 x 9 mean PQ luminance lies in that range (a dark blade on a bright floor).

A part that sways (--held-part) lies under no fixed mask, and the camera settles differently every run, so another
run's mask lies beside it: the part's outlines come from the same run, with the debug view on for a part of it
(route_session.py's +VK/AT: w:3.2+230/0.7+230/0.8+230/1.9 for GlossyFormKey: white from 0.8 to 1.9 s), each white
frame one outline of the part (the largest white area) in one phase of its sway; leave the view 0.4 s to come and
0.45 s to go, and measure once the camera has settled behind the runner (1.5 s into a run). Each measured frame is
given the outline, moved by up to HELD_SHIFT pixels, whose rim lies most on the frame's edges (each pixel's edge
counted up to HELD_EDGE PQ a pixel, so that a lamp's rim does not outweigh the part's own), and is measured
inside it, less a rim of HELD_RIM; a frame whose best rim lies on edges under HELD_FIT of the frames' median is left
out. Printed: specks as above per 10,000 pixels (over --speck and over twice that), the grain (each pixel against
the mean of the part's pixels within 4 of it: single bright pixels) and the mottle (that mean against the part's
mean within 16: the crumpled foil of a noisy reflection). Three of the frames with their outlines go to
<step>_held.png, to see that they fit; the fit is printed too (the rims' mean edge against the median candidate's).
"""

import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from frame_capture import decode_frame_to_scrgb, pq_encode, to_sdr

TILE = 20
POP = 0.02
SPECK_PIXELS = 80
SPECK_REACH = 12
HELD_SHIFT = 32
HELD_SHIFT_STEP = 4
HELD_RIM = 4
HELD_FIT = 0.75
HELD_EDGE = 0.02


def load(folder, step):
    meta = json.load(open(os.path.join(folder, f"{step}.json"), encoding="utf-8"))
    raw = os.path.join(folder, f"{step}.raw")
    frame_bytes = meta["width"] * meta["height"] * meta["bytes_per_pixel"]
    meta["count"] = os.path.getsize(raw) // frame_bytes
    times = []
    times_path = os.path.join(folder, f"{step}.times.txt")
    if os.path.exists(times_path):
        for line in open(times_path):
            _, qpc, clock = line.split()[:3]
            times.append((int(qpc), clock))
    return meta, raw, frame_bytes, times


def cuts_of(folder, step):
    """The camera cuts since the film began, for each of its frames (films from 2026-12-24 on)."""
    rows = [line.split() for line in open(os.path.join(folder, f"{step}.times.txt"))]
    if any(len(row) < 4 for row in rows):
        raise ValueError(f"{step} in {folder} was filmed before the times gave the cuts")
    return [int(row[3]) for row in rows]


def frame(meta, raw, frame_bytes, index, box=None):
    if box is not None:
        x, y, r, b = box
        if not (0 <= x < r <= meta["width"] and 0 <= y < b <= meta["height"]):
            raise ValueError(f"Box {box} outside the captured picture")
        shape = (meta["height"], meta["width"], meta["bytes_per_pixel"])
        data = np.memmap(raw, dtype=np.uint8, mode="r", offset=index * frame_bytes, shape=shape)
        part = np.ascontiguousarray(data[y:b, x:r])
        return decode_frame_to_scrgb(part, r - x, b - y, meta["dxgi_format"], meta.get("color_space", "unknown"))
    with open(raw, "rb") as f:
        f.seek(index * frame_bytes)
        return decode_frame_to_scrgb(
            f.read(frame_bytes), meta["width"], meta["height"], meta["dxgi_format"], meta.get("color_space", "unknown")
        )


def luminance_pq(rgb):
    return pq_encode((0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80.0)


def seconds_of(clock):
    h, m, s, ms = clock.split(":")
    return int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000.0


def find_pops(meta, raw, frame_bytes, min_tiles):
    """The film's pops: (frame, tiles, of them brighter, mean step in PQ, box x0 y0 x1 y1 in the film's pixels)."""
    n = meta["count"]
    th, tw = meta["height"] // TILE, meta["width"] // TILE
    tiles = np.zeros((n, th, tw), np.float32)
    for i in range(n):
        lum = luminance_pq(frame(meta, raw, frame_bytes, i))
        tiles[i] = lum[: th * TILE, : tw * TILE].reshape(th, TILE, tw, TILE).mean(axis=(1, 3))
    found = []
    for i in range(3, n - 2):
        before, after = tiles[i - 3 : i], tiles[i : i + 3]
        a, b = np.median(before, axis=0), np.median(after, axis=0)
        step = b - a
        steady = np.maximum(before.max(axis=0) - before.min(axis=0), after.max(axis=0) - after.min(axis=0))
        hit = (np.abs(step) > POP) & (steady < 0.5 * np.abs(step))
        if hit.sum() >= min_tiles:
            ys, xs = np.nonzero(hit)
            found.append(
                (
                    i,
                    int(hit.sum()),
                    int((step[hit] > 0).sum()),
                    float(np.abs(step[hit]).mean()),
                    (int(xs.min()) * TILE, int(ys.min()) * TILE, int(xs.max() + 1) * TILE, int(ys.max() + 1) * TILE),
                )
            )
    # A step is found at its frame and, more weakly, at its neighbours: keep each run's strongest frame.
    kept = []
    for f in found:
        if kept and f[0] - kept[-1][0] <= 2:
            if f[1] > kept[-1][1]:
                kept[-1] = f
        else:
            kept.append(f)
    return kept


def pops(meta, raw, frame_bytes, times, min_tiles):
    kept = find_pops(meta, raw, frame_bytes, min_tiles)
    n, th, tw = meta["count"], meta["height"] // TILE, meta["width"] // TILE
    span = (times[-1][0] - times[0][0]) / meta["qpc_frequency"] if len(times) > 1 else 0.0
    print(
        f"{n} frames of {meta['width']}x{meta['height']} (every {meta.get('every', 1)}th present, 1/"
        f"{meta.get('scale', 1)} size), {span:.1f} s" + (f", {times[0][1]} to {times[-1][1]}" if times else "")
    )
    print(
        f"pops (a tile's PQ luminance stepping more than {POP} between two frames and staying; frames with "
        f"{min_tiles} or more such tiles of {th * tw}): {len(kept)}"
    )
    for i, count, up, mean, box in kept:
        print(
            f"  frame {i:5d} {times[i][1] if times else '':12s} {count:4d} tiles ({up} brighter, {count - up} "
            f"darker), mean step {mean:.3f} PQ, within x {box[0]}-{box[2]} y {box[1]}-{box[3]}"
        )
    return kept


def during_parts(route_step):
    """ROUTE.json:N[:SKIP[:UNTIL]] -> the path and its numbers as written (the path itself holds a drive's colon, so
    the numbers are taken from the end)."""
    parts = route_step.split(":")
    numbers = []
    while len(parts) > 1 and len(numbers) < 3 and parts[-1].replace(".", "", 1).isdigit():
        numbers.insert(0, parts.pop())
    return ":".join(parts), numbers


def frames_during(times, route_step, skip_seconds=0.4):
    path, numbers = during_parts(route_step)
    index = numbers[0]
    until = None
    if len(numbers) > 1:
        skip_seconds = float(numbers[1])
    if len(numbers) > 2:
        until = float(numbers[2])
    route = json.load(open(path, encoding="utf-8"))
    start, end = route["steps"][int(index)]["qpc"]
    if until is not None:
        end = min(end, start + int(until * route["qpc_frequency"]))
    start += int(skip_seconds * route["qpc_frequency"])
    inside = [i for i, (qpc, _) in enumerate(times) if start <= qpc <= end]
    if not inside:
        sys.exit(f"no frame of the film lies in step {index} of {path}")
    return inside[0], inside[-1]


def held_mask(meta, raw, frame_bytes, first, last, white, share, erode, path):
    from scipy import ndimage

    seen = np.zeros((meta["height"], meta["width"]), np.float64)
    for i in range(first, last + 1):
        seen += luminance_pq(frame(meta, raw, frame_bytes, i)) > white
    mask = seen >= share * (last - first + 1)
    if erode > 0:
        mask = ndimage.binary_erosion(mask, iterations=erode)
    Image.fromarray((mask * 255).astype(np.uint8)).save(path)
    ys, xs = np.nonzero(mask)
    where = f"within x {xs.min()}-{xs.max() + 1} y {ys.min()}-{ys.max() + 1}" if len(xs) else "nothing"
    print(f"{path}: {int(mask.sum())} pixels white in {share:.0%} of frames {first} to {last}, less {erode}: {where}")


def speck_tops(new, over):
    """Rows and columns at peak contrast, one per small connected spot over the threshold."""
    from scipy import ndimage

    labels, n = ndimage.label(new > over)
    small = np.flatnonzero(np.bincount(labels.ravel(), minlength=n + 1)[1:] <= SPECK_PIXELS) + 1
    at = np.asarray(ndimage.maximum_position(new, labels, small) if len(small) else [], dtype=np.intp)
    at = at.reshape(-1, 2)
    return at[:, 0], at[:, 1]


def squares(meta, raw, frame_bytes, first, last, held, size, rim, threshold, level, name):
    from scipy import ndimage

    height, width = meta["height"], meta["width"]
    x0, y0 = (meta.get("crop") or [0, 0])[:2]
    scale = meta.get("scale", 1)
    ys, xs = np.mgrid[0:height, 0:width]
    ox, oy = x0 + xs * scale, y0 + ys * scale  # the picture's own pixels
    odd = ((ox // size + oy // size) % 2).astype(bool)
    inside = (np.minimum(ox % size, size - 1 - ox % size) >= rim) & (np.minimum(oy % size, size - 1 - oy % size) >= rim)
    held_colour = inside & (odd == (held == "odd"))
    traced_colour = inside & (odd != (held == "odd"))
    levels = (threshold, 2 * threshold)
    rows = []  # a frame: for traced then held: pixels, specks over each level, the grain's sum, the nits' sum
    before = luminance_pq(frame(meta, raw, frame_bytes, max(first - 1, 0)))
    for i in range(max(first, 1), last + 1):
        rgb = frame(meta, raw, frame_bytes, i)
        lum = luminance_pq(rgb)
        nits = (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80.0
        mean9 = ndimage.uniform_filter(lum, size=9)
        new = lum - ndimage.maximum_filter(before, size=2 * SPECK_REACH + 1)
        before = lum
        kept = np.ones_like(odd) if level is None else (mean9 >= level[0]) & (mean9 <= level[1])
        tops = []  # a level: the brightest pixel (its rows, its columns) of each new spot of at most SPECK_PIXELS
        for over in levels:
            tops.append(speck_tops(new, over))
        row = []
        for colour in (traced_colour & kept, held_colour & kept):
            row.append(float(colour.sum()))
            for top_rows, top_columns in tops:
                row.append(float(colour[top_rows, top_columns].sum()))
            row.append(float(np.abs(lum - mean9)[colour].sum()))
            row.append(float(nits[colour].sum()))
        rows.append(row)
    r = np.array(rows)
    n = len(rows)
    traced, held_rows = r[:, :5], r[:, 5:]

    def rate(part, column):  # per 10,000 pixels a frame, the frames pooled
        return part[:, column].sum() / max(part[:, 0].sum(), 1.0) * 1e4

    def difference(column, scale_by):  # traced less held, a frame, with its standard error over the frames
        d = traced[:, column] / np.maximum(traced[:, 0], 1.0) - held_rows[:, column] / np.maximum(held_rows[:, 0], 1.0)
        return d.mean() * scale_by, d.std(ddof=1) / np.sqrt(n) * scale_by if n > 1 else 0.0

    print(
        f"{name}: squares of {size} pixels less a rim of {rim}, the hold on the {held} ones, frames {max(first, 1)} to "
        f"{last}: {traced[:, 0].mean():.0f} traced and {held_rows[:, 0].mean():.0f} held pixels a frame"
    )
    for k, over in enumerate(levels):
        d, se = difference(1 + k, 1e4)
        print(
            f"  specks over {over:g} PQ per 10,000 pixels a frame: traced {rate(traced, 1 + k):.3f}, held "
            f"{rate(held_rows, 1 + k):.3f}, traced less held {d:+.3f} +- {se:.3f}"
        )
    d, se = difference(3, 1.0)
    print(
        f"  grain: traced {traced[:, 3].sum() / traced[:, 0].sum():.5f} PQ, held "
        f"{held_rows[:, 3].sum() / held_rows[:, 0].sum():.5f}, traced less held {d:+.5f} +- {se:.5f}"
    )
    d, se = difference(4, 1.0)
    print(
        f"  level: traced {traced[:, 4].sum() / traced[:, 0].sum():.3f} nits, held "
        f"{held_rows[:, 4].sum() / held_rows[:, 0].sum():.3f}, traced less held {d:+.3f} +- {se:.3f}"
    )


def held_part(meta, raw, frame_bytes, times, spec, white, threshold, name, out):
    from scipy import ndimage

    parts = spec.split(":")
    white_from, _, white_to = parts.pop().partition("-")
    seen_from, _, seen_to = parts.pop().partition("-")
    route_step = ":".join(parts)
    first, last = frames_during(times, f"{route_step}:{seen_from}:{seen_to}")
    white_first, white_last = frames_during(times, f"{route_step}:{white_from}:{white_to}")
    height, width = meta["height"], meta["width"]
    outlines = []  # a white frame's part: its rim's pixels (every third) and its inside
    for i in range(white_first, white_last + 1):
        labels, n = ndimage.label(
            ndimage.binary_opening(luminance_pq(frame(meta, raw, frame_bytes, i)) > white, iterations=2)
        )
        if n == 0:
            continue
        sizes = ndimage.sum(np.ones((height, width), np.uint8), labels, range(1, n + 1))
        part = ndimage.binary_fill_holes(labels == int(np.argmax(sizes)) + 1)
        ys, xs = np.nonzero(part & ~ndimage.binary_erosion(part))
        outlines.append((i, ys[::3], xs[::3], ndimage.binary_erosion(part, iterations=HELD_RIM)))
    if not outlines:
        sys.exit(f"no white part in frames {white_first} to {white_last}: was the debug view on?")
    shifts = [
        (dy, dx)
        for dy in range(-HELD_SHIFT, HELD_SHIFT + 1, HELD_SHIFT_STEP)
        for dx in range(-HELD_SHIFT, HELD_SHIFT + 1, HELD_SHIFT_STEP)
    ]
    # Each frame's best outline first (the fit decides which frames count), then the measures.
    fitted, typical = [], []
    for i in range(first, last + 1):
        edges = ndimage.gaussian_gradient_magnitude(luminance_pq(frame(meta, raw, frame_bytes, i)), sigma=2.0)
        edges = np.minimum(edges, HELD_EDGE)  # how much of the rim lies on an edge, not how strong a few are
        best, scores = (-1.0, None, 0, 0), []
        for _, ys, xs, inside in outlines:
            for dy, dx in shifts:
                score = float(edges[np.clip(ys + dy, 0, height - 1), np.clip(xs + dx, 0, width - 1)].mean())
                scores.append(score)
                if score > best[0]:
                    best = (score, inside, dy, dx)
        fitted.append(best)
        typical.append(float(np.median(scores)))
    floor = HELD_FIT * float(np.median([f[0] for f in fitted]))
    good = [first + k for k, f in enumerate(fitted) if f[0] >= floor]
    counts = {threshold: [], 2 * threshold: []}
    kept_pixels, grain, mottle, shown = [], [], [], []
    for i in good:
        _, inside, dy, dx = fitted[i - first]
        rgb = frame(meta, raw, frame_bytes, i)
        lum = luminance_pq(rgb)
        before = luminance_pq(frame(meta, raw, frame_bytes, i - 1))
        kept = ndimage.shift(inside.astype(np.uint8), (dy, dx), order=0) > 0
        new = lum - ndimage.maximum_filter(before, size=2 * SPECK_REACH + 1)
        for level, into in counts.items():
            labels, n = ndimage.label((new > level) & kept)
            sizes = np.asarray(ndimage.sum(kept, labels, range(1, n + 1))) if n else np.zeros(0)
            into.append(int((sizes <= SPECK_PIXELS).sum()))
        inside9 = np.maximum(ndimage.uniform_filter(kept.astype(np.float32), size=9), 1e-6)
        inside33 = np.maximum(ndimage.uniform_filter(kept.astype(np.float32), size=33), 1e-6)
        on_part = np.where(kept, lum, 0).astype(np.float32)
        mean9 = ndimage.uniform_filter(on_part, size=9) / inside9
        mean33 = ndimage.uniform_filter(on_part, size=33) / inside33
        grain.append(np.abs(lum - mean9)[kept])
        mottle.append(np.abs(mean9 - mean33)[kept])
        kept_pixels.append(int(kept.sum()))
        if i in (good[0], good[len(good) // 2], good[-1]):
            picture = to_sdr(rgb)
            picture[kept & ~ndimage.binary_erosion(kept, iterations=2)] = 255
            ys, xs = np.nonzero(kept)
            y0, y1 = max(int(ys.min()) - 60, 0), min(int(ys.max()) + 60, height)
            x0, x1 = max(int(xs.min()) - 60, 0), min(int(xs.max()) + 60, width)
            shown.append(Image.fromarray(picture[y0:y1, x0:x1]))
    if shown:
        strip = Image.new("RGB", (sum(s.width for s in shown) + 4 * (len(shown) - 1), max(s.height for s in shown)))
        x = 0
        for s in shown:
            strip.paste(s, (x, 0))
            x += s.width + 4
        strip.save(os.path.join(out, f"{name}_held.png"))
    pixels = float(np.mean(kept_pixels))
    grain, mottle = np.concatenate(grain), np.concatenate(mottle)
    print(
        f"{name}: the held part, {len(good)} of frames {first} to {last} (the rest's outline did not fit) by the "
        f"outlines of the {len(outlines)} white frames {white_first} to {white_last}: {pixels:.0f} pixels a frame; the "
        f"rims' edge {np.mean([fitted[i - first][0] for i in good]):.4f} PQ a pixel (the median candidate's "
        f"{np.mean(typical):.4f})"
    )
    print(
        "  specks a frame per 10,000 pixels: "
        + ", ".join(f"{np.mean(c) / pixels * 1e4:.3f} over {level:g} PQ" for level, c in counts.items())
    )
    print(
        f"  grain {grain.mean():.5f} PQ (99th percentile {np.percentile(grain, 99):.4f}, 99.9th "
        f"{np.percentile(grain, 99.9):.4f}); mottle {mottle.mean():.5f} PQ (99th {np.percentile(mottle, 99):.4f})"
    )


def specks(meta, raw, frame_bytes, box, first, last, threshold, only=None):
    from scipy import ndimage

    x0, y0, x1, y1 = box
    if only is not None:
        only = only[y0:y1, x0:x1]
    rows, steps, grain = [], [], []
    weight = np.float32(1)
    if only is not None:
        weight = np.maximum(ndimage.uniform_filter(only.astype(np.float32), size=9), 1e-6)
    before = luminance_pq(frame(meta, raw, frame_bytes, max(first - 1, 0), box))
    for i in range(max(first, 1), last + 1):
        lum = luminance_pq(frame(meta, raw, frame_bytes, i, box))
        mask = lum - ndimage.maximum_filter(before, size=2 * SPECK_REACH + 1) > threshold
        if only is not None:
            mask &= only
            steps.append(np.abs(lum - before)[only])
            near = ndimage.uniform_filter(np.where(only, lum, 0).astype(np.float32), size=9) / weight
            grain.append(np.abs(lum - near)[only])
        before = lum
        labels, n = ndimage.label(mask)
        sizes = np.asarray(ndimage.sum(mask, labels, range(1, n + 1))) if n else np.zeros(0)
        small = sizes[sizes <= SPECK_PIXELS]
        rows.append((i, len(small), int(small.sum())))
    counts = np.array([r[1] for r in rows], np.float64)
    pixels = np.array([r[2] for r in rows], np.float64)
    on = f" on the mask's {int(only.sum())} pixels" if only is not None else ""
    print(
        f"specks in x {x0}-{x1} y {y0}-{y1}{on}, frames {first} to {last} (new, over the frame before by {threshold} "
        f"PQ, at most {SPECK_PIXELS} pixels each): a frame {counts.mean():.2f} (median {np.median(counts):.0f}, most "
        f"{counts.max():.0f}), their pixels {pixels.mean():.1f}"
    )
    worst = sorted(rows, key=lambda r: -r[1])[:5]
    print("  most in frames " + ", ".join(f"{i} ({c})" for i, c, _ in worst))
    if steps:
        all_steps, all_grain = np.concatenate(steps), np.concatenate(grain)
        print(
            f"  the mask's step from frame to frame: mean {all_steps.mean():.4f} PQ, 99th percentile "
            f"{np.percentile(all_steps, 99):.4f}, 99.9th {np.percentile(all_steps, 99.9):.4f}"
        )
        print(
            f"  the mask's grain within a frame: mean {all_grain.mean():.4f} PQ, 99th percentile "
            f"{np.percentile(all_grain, 99):.4f}, 99.9th {np.percentile(all_grain, 99.9):.4f}"
        )
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder")
    parser.add_argument("step")
    parser.add_argument("--frames", default="", help="frames to write as PNG: 12,40-44")
    parser.add_argument("--at", default="", help="a local time HH:MM:SS:mmm: the frames around it")
    parser.add_argument("--sheet", default="", help="FIRST:LAST:STEP: a contact sheet")
    parser.add_argument("--columns", type=int, default=6)
    parser.add_argument("--tiles", type=int, default=6, help="tiles that must step for a frame to count as a pop")
    parser.add_argument("--out", default="", help="folder for the pictures (default: FOLDER)")
    parser.add_argument("--specks", default="", help="X0,Y0,X1,Y1: count the sparkle in that box")
    parser.add_argument("--range", default="", help="with --specks: FIRST:LAST frames (default: all)")
    parser.add_argument("--during", default="", help="with --specks: ROUTE.json:N, the frames of that route step")
    parser.add_argument("--speck", type=float, default=0.05, help="PQ over the surroundings that makes a speck")
    parser.add_argument("--mask", default="", help="with --specks: a PNG the film's size, white where to count")
    parser.add_argument("--held-mask", default="", help="write the PNG of what stays white through the frames")
    parser.add_argument("--white", type=float, default=0.6, help="with --held-mask: PQ luminance that counts as white")
    parser.add_argument("--share", type=float, default=0.9, help="with --held-mask: the share of frames it must be")
    parser.add_argument("--erode", type=int, default=6, help="with --held-mask: pixels taken off the mask's rim")
    parser.add_argument("--held-part", default="", help="ROUTE.json:N:FROM-TO:WHITE_FROM-WHITE_TO: a swaying part")
    parser.add_argument("--squares", default="", choices=["", "even", "odd"], help="the paired test: the held colour")
    parser.add_argument(
        "--square", type=int, default=128, help="with --squares: a square's side in the picture's pixels"
    )
    parser.add_argument("--rim", type=int, default=24, help="with --squares: pixels left out along each square's edge")
    parser.add_argument("--level", default="", help="with --squares: LO:HI, the 9x9 mean PQ luminance to count on")
    args = parser.parse_args()
    meta, raw, frame_bytes, times = load(args.folder, args.step)
    out = args.out or args.folder
    os.makedirs(out, exist_ok=True)
    wanted = []
    for part in [p for p in args.frames.split(",") if p]:
        a, _, b = part.partition("-")
        wanted += list(range(int(a), int(b or a) + 1))
    if args.at and times:
        t = seconds_of(args.at)
        nearest = min(range(len(times)), key=lambda i: abs(seconds_of(times[i][1]) - t))
        wanted += [i for i in (nearest - 1, nearest, nearest + 1) if 0 <= i < meta["count"]]
    for i in wanted:
        if not 0 <= i < meta["count"]:
            continue
        path = os.path.join(out, f"{args.step}_f{i:04d}.png")
        Image.fromarray(to_sdr(frame(meta, raw, frame_bytes, i))).save(path)
        print(f"{path} ({times[i][1] if times else ''})")
    if args.sheet:
        first, last, step = (int(v) for v in args.sheet.split(":"))
        picks = list(range(first, min(last, meta["count"] - 1) + 1, step))
        w, h = meta["width"] // 4, meta["height"] // 4
        rows = (len(picks) + args.columns - 1) // args.columns
        sheet = Image.new("RGB", (args.columns * w, rows * h))
        for k, i in enumerate(picks):
            small = Image.fromarray(to_sdr(frame(meta, raw, frame_bytes, i))).resize((w, h), Image.Resampling.BILINEAR)
            sheet.paste(small, ((k % args.columns) * w, (k // args.columns) * h))
        path = os.path.join(out, f"{args.step}_sheet.png")
        sheet.save(path)
        print(f"{path}: frames {picks[0]} to {picks[-1]} every {step}, {args.columns} a row")
    first, last = 0, meta["count"] - 1
    if args.specks or args.held_mask or args.squares:
        first, _, last = args.range.partition(":")
        first, last = int(first or 0), min(int(last or meta["count"] - 1), meta["count"] - 1)
        if args.during:
            first, last = frames_during(times, args.during)
    if args.held_mask:
        held_mask(meta, raw, frame_bytes, first, last, args.white, args.share, args.erode, args.held_mask)
    if args.specks:
        only = np.asarray(Image.open(args.mask).convert("L")) > 127 if args.mask else None
        if only is not None and only.shape != (meta["height"], meta["width"]):
            sys.exit(f"{args.mask} is {only.shape[1]}x{only.shape[0]}, the film {meta['width']}x{meta['height']}")
        specks(meta, raw, frame_bytes, [int(v) for v in args.specks.split(",")], first, last, args.speck, only)
    if args.squares:
        level = [float(v) for v in args.level.split(":")] if args.level else None
        squares(meta, raw, frame_bytes, first, last, args.squares, args.square, args.rim, args.speck, level, args.step)
    if args.held_part:
        held_part(meta, raw, frame_bytes, times, args.held_part, args.white, args.speck, args.step, out)
    if not (wanted or args.sheet or args.specks or args.held_mask or args.held_part or args.squares):
        pops(meta, raw, frame_bytes, times, args.tiles)


if __name__ == "__main__":
    main()
