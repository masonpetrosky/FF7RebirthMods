"""tile_ratio.py FOLDER NAME ROUTE.json STEP [--times 0.1,0.2,...] [--map OUT.png] [--squares even|odd [--square 128]]

During route step STEP (a wait: the camera stands), each tile's luminance (20 x 20 kept pixels, linear nits) at some
times into the step over its luminance at the step's end (the mean of the last half second): the distribution of that
ratio over the picture's tiles (percentiles, shares below 0.5 / 0.8 and above 1.25 / 2, and the share more than 10%
off the median tile's ratio either way). A picture whose light is still arriving has tiles well under 1; exposure
adapting moves every tile alike (the median). People who walk or sway change their tiles under any lighting, so the
last column counts the same share among the tiles that hold still at the end alone (every frame of the step's last
second within STILL of the end's mean; how many do is printed, and a light that is still arriving there lowers it:
compare with the game's own lighting on the same route). --map writes the ratio maps side by side (mid grey: 1;
black: half or less; white: double or more). --squares even|odd: a film of the paired test (a change shown on one
colour of squares of --square picture pixels, film.py --squares: pt_debug 32 / 32768 the glow lights), the table for
the tiles wholly inside a square of that colour and then for those inside the others, each against its own median:
both forms through the same turn in the same frames."""

import json
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import film

TILE = 20
STILL = 0.05


def main():
    folder, name, route_path, step = sys.argv[1:5]
    step = int(step)
    times_arg = sys.argv[sys.argv.index("--times") + 1] if "--times" in sys.argv else "0.1,0.2,0.3,0.5,0.75,1,1.5,2"
    out_map = sys.argv[sys.argv.index("--map") + 1] if "--map" in sys.argv else ""
    squares = sys.argv[sys.argv.index("--squares") + 1] if "--squares" in sys.argv else ""
    size = int(sys.argv[sys.argv.index("--square") + 1]) if "--square" in sys.argv else 128
    meta, raw, frame_bytes, times = film.load(folder, name)
    route = json.load(open(route_path, encoding="utf-8"))
    start, end = route["steps"][step]["qpc"]
    freq = route["qpc_frequency"]
    inside = [i for i, (qpc, _) in enumerate(times) if start <= qpc <= end]
    seconds = [(times[i][0] - start) / freq for i in inside]
    length = (end - start) / freq
    th, tw = meta["height"] // TILE, meta["width"] // TILE

    def tiles_of(i):
        rgb = film.frame(meta, raw, frame_bytes, i)
        lum = (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80.0
        return lum[: th * TILE, : tw * TILE].reshape(th, TILE, tw, TILE).mean(axis=(1, 3))

    late = {i: tiles_of(i) for i, s in zip(inside, seconds) if s >= length - 1.0}
    ref = np.mean([late[i] for i, s in zip(inside, seconds) if s >= length - 0.5], axis=0)
    still = np.max([np.abs(tiles / np.maximum(ref, 1e-4) - 1) for tiles in late.values()], axis=0) <= STILL
    print(
        f"{name} step {step} ({route['steps'][step]['step']}): each tile's nits over its nits at the step's end;"
        f" {100 * still.mean():.1f}% of the tiles hold still in its last second"
    )
    classes = [("", np.ones((th, tw), dtype=bool))]
    if squares:  # a tile counts where it lies wholly inside one square (the picture's own pixels, as film.py's)
        x0, y0 = (meta.get("crop") or [0, 0])[:2]
        scale = meta.get("scale", 1)
        left, top = x0 + np.arange(tw) * TILE * scale, y0 + np.arange(th) * TILE * scale
        right, bottom = left + (TILE - 1) * scale, top + (TILE - 1) * scale
        whole = (top // size == bottom // size)[:, None] & (left // size == right // size)[None, :]
        odd = ((top[:, None] // size + left[None, :] // size) % 2).astype(bool)
        changed = whole & (odd == (squares == "odd"))
        classes = [(f"the {squares} squares, the change", changed), ("the other squares", whole & ~changed)]
    maps = []
    ratios = {}
    for t in [float(x) for x in times_arg.split(",")]:
        if t > length:
            continue
        k = int(np.argmin([abs(s - t) for s in seconds]))
        ratios[t] = tiles_of(inside[k]) / np.maximum(ref, 1e-4)
        grey = np.clip(0.5 + 0.5 * np.log2(np.maximum(ratios[t], 1e-4)), 0, 1)
        maps.append(np.kron(grey, np.ones((8, 8))))
    for label, kept in classes:
        if label:
            print(f"  {label}: {kept.sum()} tiles, {(kept & still).sum()} of them still")
        print(
            "   s     p5    p25  median   p75    p95   under 0.5  under 0.8  over 1.25  over 2  10% off the median"
            "  of the still tiles"
        )
        for t, all_tiles in ratios.items():
            ratio, held = all_tiles[kept], all_tiles[kept & still]
            p = np.percentile(ratio, [5, 25, 50, 75, 95])
            print(
                f"  {t:4.2f} {p[0]:6.2f} {p[1]:6.2f} {p[2]:6.2f} {p[3]:6.2f} {p[4]:6.2f}"
                f"   {100 * np.mean(ratio < 0.5):6.1f}%   {100 * np.mean(ratio < 0.8):6.1f}%"
                f"   {100 * np.mean(ratio > 1.25):6.1f}%  {100 * np.mean(ratio > 2):5.1f}%"
                f"   {100 * np.mean(np.abs(ratio / p[2] - 1) > 0.1):6.1f}%"
                f"          {100 * np.mean(np.abs(held / p[2] - 1) > 0.1) if held.size else 0:6.1f}%"
            )
    if out_map and maps:
        gap = np.ones((maps[0].shape[0], 6))
        row = np.concatenate([x for m in maps for x in (m, gap)][:-1], axis=1)
        Image.fromarray((row * 255).astype(np.uint8)).save(out_map)
        print(out_map)


if __name__ == "__main__":
    main()
