"""Our sun shadows against the game's at one spot, from a noise session's frames: where ours is brighter or darker
than the game's beyond the run's own scatter, with crops of those places at full size (docs/plan.md, stage 2's checks).

shadow_ab.py RUN_DIR [--ours all-on] [--theirs raytracing-off] [--threshold 0.05] [--crops 6] [--out DIR]

RUN_DIR is FF7RebirthMods' `noise_session.py OUT_DIR --only raytracing --rounds 2` (its states.json and raw frames:
3840x2160 rgba float16 scRGB). Ours is the mean frame of the --ours states, the game's the mean of the --theirs states;
their luminance is compared on the PQ scale (SMPTE ST 2084: a step looks the same from shadow to sun). The scatter is
the same comparison between the first and the last --ours state (characters and water moving, DLSS, the run's noise).
Writes to --out (default RUN_DIR/ab):
  - ours-mean.png, theirs-mean.png: the two mean frames in SDR (as noise_session.py maps them);
  - ab-difference.png: ours minus the game's in PQ, gray = the same, white = ours brighter, black = ours darker
    (0.1 PQ to full white or black); aa-difference.png: the scatter, drawn the same way;
  - ab-brighter.png, ab-darker.png: white where the difference passes --threshold that way;
  - crop-NN-<brighter|darker>-x<X>-y<Y>.png: for the --crops tiles of 120 px with the most such pixels beyond the
    scatter's in the same tile, 480 px around the tile: ours | the game's | the difference, at full size;
  - ab.json: the numbers printed.
Run with Documents\\Tools\\Python\\analysis (numpy, Pillow).
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

MODS_TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "FF7RebirthMods", "tools")
sys.path.insert(0, MODS_TOOLS)
from noise_session import FRAME_BYTES, H, W, frames_of, pq, to_sdr  # noqa: E402

TILE = 120
CROP = 480
DIFF_WHITE = 0.1  # PQ difference drawn full white or black


def mean_frame(raw):
    total = np.zeros((H, W, 3), np.float64)
    n = 0
    for frame in frames_of(raw):
        total += frame
        n += 1
    if n == 0:
        sys.exit(f"{raw}: no frames")
    return (total / n).astype(np.float32), n


def luminance_pq(rgb):
    return pq((0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]) * 80.0).astype(np.float32)


def difference_image(d):
    return Image.fromarray((np.clip(0.5 + 0.5 * d / DIFF_WHITE, 0, 1) * 255 + 0.5).astype(np.uint8))


def tile_counts(mask):
    return mask.reshape(H // TILE, TILE, W // TILE, TILE).sum(axis=(1, 3))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run_dir")
    parser.add_argument("--ours", default="all-on", help="the states with our shadows (default all-on)")
    parser.add_argument("--theirs", default="raytracing-off",
                        help="the states with the game's shadows (default raytracing-off)")
    parser.add_argument("--threshold", type=float, default=0.05, help="PQ difference that counts (default 0.05)")
    parser.add_argument("--crops", type=int, default=6, help="crops each way (default 6)")
    parser.add_argument("--out", default="", help="output folder (default RUN_DIR/ab)")
    args = parser.parse_args()
    out = args.out or os.path.join(args.run_dir, "ab")
    os.makedirs(out, exist_ok=True)

    with open(os.path.join(args.run_dir, "states.json")) as f:
        states = json.load(f)["states"]
    for i, s in enumerate(states):  # the raw frames beside states.json, whatever folder the run was started from
        s["raw"] = os.path.join(args.run_dir, f"{i:02d}-{s['name']}.raw")
    ours = [s for s in states if s["name"] == args.ours]
    theirs = [s for s in states if s["name"] == args.theirs]
    if len(ours) < 2 or not theirs:
        sys.exit(f"need two or more '{args.ours}' states and one or more '{args.theirs}' (found {len(ours)}, "
                 f"{len(theirs)})")
    for s in ours + theirs:
        if not os.path.exists(s["raw"]) or os.path.getsize(s["raw"]) < FRAME_BYTES:
            sys.exit(f"{s['raw']}: missing (the raw frames are needed)")

    print(f"means of {len(ours)} '{args.ours}' and {len(theirs)} '{args.theirs}' states...", flush=True)
    means = {}
    for s in ours + theirs:
        means[s["raw"]], frames = mean_frame(s["raw"])
        print(f"  {os.path.basename(s['raw'])}: {frames} frames", flush=True)
    ours_rgb = np.mean([means[s["raw"]] for s in ours], axis=0)
    theirs_rgb = np.mean([means[s["raw"]] for s in theirs], axis=0)
    Image.fromarray(to_sdr(ours_rgb)).save(os.path.join(out, "ours-mean.png"))
    Image.fromarray(to_sdr(theirs_rgb)).save(os.path.join(out, "theirs-mean.png"))

    d = luminance_pq(ours_rgb) - luminance_pq(theirs_rgb)
    aa = luminance_pq(means[ours[0]["raw"]]) - luminance_pq(means[ours[-1]["raw"]])
    difference_image(d).save(os.path.join(out, "ab-difference.png"))
    difference_image(aa).save(os.path.join(out, "aa-difference.png"))
    t = args.threshold
    result = {"threshold": t, "ours": args.ours, "theirs": args.theirs, "pixels": W * H}
    ours_sdr, theirs_sdr = to_sdr(ours_rgb), to_sdr(theirs_rgb)
    for kind, sign in (("brighter", 1.0), ("darker", -1.0)):
        mask = sign * d > t
        scatter = np.abs(aa) > t  # the scatter either way: what moves differs both ways
        Image.fromarray(mask.astype(np.uint8) * 255).save(os.path.join(out, f"ab-{kind}.png"))
        over = tile_counts(mask).astype(np.int64) - tile_counts(scatter).astype(np.int64)
        order = np.argsort(over.ravel())[::-1]
        tiles = []
        for k in order:
            r, c = divmod(int(k), W // TILE)
            if over[r, c] <= 0 or len(tiles) == args.crops:
                break
            x, y = c * TILE, r * TILE
            if any(t["x0"] <= x < t["x0"] + CROP and t["y0"] <= y < t["y0"] + CROP for t in tiles):
                continue  # inside an earlier crop: each crop shows another place
            x0 = min(max(x + TILE // 2 - CROP // 2, 0), W - CROP)
            y0 = min(max(y + TILE // 2 - CROP // 2, 0), H - CROP)
            region = (slice(y0, y0 + CROP), slice(x0, x0 + CROP))
            diff = np.array(difference_image(d[region]))
            strip = np.concatenate([ours_sdr[region], theirs_sdr[region], np.repeat(diff[..., None], 3, axis=2)],
                                   axis=1)
            name = f"crop-{len(tiles):02d}-{kind}-x{x}-y{y}.png"
            Image.fromarray(strip).save(os.path.join(out, name))
            tiles.append({"x": x, "y": y, "x0": x0, "y0": y0, "pixels": int(tile_counts(mask)[r, c]),
                          "scatter_pixels": int(tile_counts(scatter)[r, c]), "crop": name})
        result[kind] = {"share": float(mask.mean()), "scatter_share": float((sign * aa > t).mean()),
                        "tiles_over_scatter": int((over > 0).sum()), "tiles": tiles}
        print(f"ours {kind} than the game's by more than {t} PQ: {100 * mask.mean():.3f}% of the pixels (the "
              f"scatter's {100 * (sign * aa > t).mean():.3f}%); tiles beyond the scatter {int((over > 0).sum())} of "
              f"{over.size}: " + ", ".join(f"({e['x']},{e['y']}) {e['pixels']} px" for e in tiles), flush=True)
    result["median_abs_difference"] = float(np.median(np.abs(d)))
    result["median_abs_scatter"] = float(np.median(np.abs(aa)))
    print(f"median |difference| {result['median_abs_difference']:.4f} PQ, the scatter's "
          f"{result['median_abs_scatter']:.4f}; written to {out}")
    with open(os.path.join(out, "ab.json"), "w") as f:
        json.dump(result, f, indent=1)


if __name__ == "__main__":
    main()
