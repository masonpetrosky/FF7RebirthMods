"""Measure fine detail that changes between distinct pictures of a compare_film recording.

    python tools/measurements/moving_grain.py FOLDER [--start S --end S] [--box X,Y,W,H] [--csv FILE] [--map FILE.npz]
    python tools/measurements/moving_grain.py FOLDER --helicopter [--start 20 --end 26]
    python tools/measurements/moving_grain.py FOLDER --beam --start 22 --end 27 --cut-near 25.8
    python tools/measurements/moving_grain.py FOLDER --party
    python tools/measurements/moving_grain.py FOLDER --rufus --start 23 --end 26

Each score is a mean absolute change in 8-bit video luma codes after motion compensation
and removal of the local mean. The peak is the worst 3 by 3 neighbourhood of 48-pixel
tiles, by its median tile. Inspect the reported places at full size. Disocclusion, subtitles,
fine moving textures and independently moving layers can change detail too. The CSV and map include
camera cuts. --helicopter checks Chapter 14's ceiling and rear wall in a 4K compare_film.py recording with --gain 3.
--beam separately measures the strip above the lamp that crosses the ceiling sample's lower edge.
--party reports hair and fur in a 40-second compare_film party run with --gain 2. Check framing in the film.
"""

import argparse
import csv
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np

TILE = 48
SCALE = 8
CEILING = (1710, 680, 145, 60)
WALL = (1560, 800, 150, 42)
BEAM = (1650, 760, 100, 46)
# Behind the right shoulder in the close-up. The window moves into the edge later.
RAIL = (3140, 835, 360, 100)
EDGE = (3750, 820, 80, 600)
# Four rays gave 0.51 to 0.55 in both panels. Two left a visible moving patch over the window at 1.48.
CABIN_LIMIT = 1.0

# Combat Settings, after each turn settles. Leave the glowing party selector outside the boxes.
PORTRAITS = (
    ("Cloud", (790, 410, 425, 305)),
    ("Barret", (995, 700, 440, 394)),
    ("Tifa", (920, 125, 550, 390)),
    ("Aerith", (1060, 265, 320, 384)),
    ("Red XIII", (700, 1160, 188, 320)),  # shoulder, below the arc of the flame
    ("Yuffie", (740, 117, 380, 470)),
    ("Cait Sith", (960, 721, 315, 254)),  # cheek, clear of the crown
)


def tiles(picture):
    """Mean over every pixel of each tile, without rounding sub-code differences to zero."""
    sums = cv2.integral(picture, sdepth=cv2.CV_32S)[::TILE, ::TILE]
    return np.diff(np.diff(sums, axis=0), axis=1).astype(np.float32) / TILE**2


def detail(picture):
    return cv2.addWeighted(picture, 1, cv2.blur(picture, (11, 11)), -1, 128)


class Motion:
    def __init__(self, size):
        self.size = size
        w, h = size
        self.flow = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_ULTRAFAST)
        self.flow.setFinestScale(0)  # input is already downsampled, keep motion on eight-pixel features
        self.grid = np.dstack(np.meshgrid(np.arange(w, dtype=np.float32), np.arange(h, dtype=np.float32)))

    def change(self, before, after):
        """Follow the larger shapes backwards. Only motion estimation sees a smaller picture."""
        old, old_detail = before
        new, new_detail = after
        flow = self.flow.calc(new, old, None) * SCALE
        coords = cv2.resize(flow, self.size)
        cv2.add(coords, self.grid, dst=coords)
        moved = cv2.remap(old_detail, coords, None, cv2.INTER_LINEAR, borderMode=cv2.BORDER_REPLICATE)
        return cv2.absdiff(new_detail, moved)


def prepare(picture):
    small = cv2.resize(picture, None, fx=1 / SCALE, fy=1 / SCALE, interpolation=cv2.INTER_AREA)
    return small, detail(picture)


def track_rail(picture):
    """Follow the dark vertical seam at the end of the rail while it slides right."""
    line = picture[835:935, 3050:].mean(axis=0)
    means = np.convolve(line, np.full(20, 0.05), mode="valid")
    drops = means[480:-20] - means[500:]
    k = int(drops.argmax()) + 500
    # In the game's own lighting this feature can be completely black.
    if drops.max() < 3 or line[k + 10 : k + 30].mean() > 21:
        return np.nan, np.nan
    return 3050 + k, line[k - 460 : k - 140].mean()


def measure(pictures, box=None, fields=None, wall=None, track=False):
    last = None
    motion = None
    for frame, second, picture in pictures:
        current = prepare(picture)
        if last is None:
            motion = Motion(picture.shape[::-1])
            last = current
            continue
        assert motion is not None
        jump = cv2.mean(cv2.absdiff(current[0], last[0]))[0]
        change = motion.change(last, current)
        # The chapter title and subtitles stay put over moving scenery. Also try zero motion per tile.
        field = np.minimum(tiles(change), tiles(cv2.absdiff(current[1], last[1])))
        last = current
        if fields is not None:
            fields.append(field)
        patch = cv2.medianBlur(field, 3)[1:-1, 1:-1]
        _, peak, _, (col, row) = cv2.minMaxLoc(patch)
        x, y = (col + 1) * TILE + TILE // 2, (row + 1) * TILE + TILE // 2
        result = dict(frame=frame, seconds=second, step=jump, peak=peak, x=x, y=y)
        if track:
            result["seam"], result["tracked"] = track_rail(picture)
        for prefix, region in (("", box), ("wall_", wall)):
            if not region:
                continue
            left, top, w, h = region
            area = np.s_[top : top + h, left : left + w]
            result[prefix + "change"] = cv2.mean(change[area])[0]
            result[prefix + "detail"] = cv2.mean(cv2.absdiff(current[1][area], 128))[0]
            result[prefix + "luma"] = cv2.mean(picture[area])[0]
        yield result


def frames(folder, start, end):
    """Keep the recorder's actual present IDs. A repeated screen tick is not evidence of stability."""
    with (folder / "film.csv").open(encoding="utf-8") as f:
        header = f.readline().split()
        w, h, hz = int(header[1]), int(header[3].rstrip(",")), float(header[4])
        clock = [(int(r["frame"]), int(r["present"])) for r in csv.DictReader(f)]
    if (w, h, hz) != (3840, 2160, 60) or any(i != n or p <= 0 for n, (i, p) in enumerate(clock)):
        raise ValueError("Expected a complete 4K 60 Hz screen_film clock")
    first = round(start * hz)
    stop = len(clock) if end is None else round(end * hz)
    if not 0 <= first < stop <= len(clock):
        raise ValueError("Requested span outside recording")
    command = ["ffmpeg", "-v", "error", "-xerror", "-hwaccel", "cuda", "-ss", f"{max(0, first - 0.4) / hz:.6f}"]
    command += ["-i", str(folder / "film.mkv"), "-vf", "extractplanes=y", "-fps_mode", "passthrough"]
    command += ["-frames:v", str(stop - first), "-f", "rawvideo", "-"]
    with subprocess.Popen(command, stdout=subprocess.PIPE, bufsize=w * h) as decoder:
        assert decoder.stdout is not None
        previous = 0
        try:
            for index, present in clock[first:stop]:
                data = decoder.stdout.read(w * h)
                if len(data) != w * h:
                    raise EOFError(f"Short film at frame {index}")
                if present < previous:
                    raise ValueError("Screen presents out of order")
                if present != previous:
                    yield index, index / hz, np.frombuffer(data, np.uint8).reshape(h, w)
                    previous = present
            if decoder.wait(timeout=15):
                raise ValueError("Film decode failed")
        finally:
            if decoder.poll() is None:
                decoder.kill()


def rufus_cut(rows, near=24):
    cuts = [r["frame"] for r in rows if abs(r["seconds"] - near) <= 1 and r["step"] > 15]
    if len(cuts) != 1:
        raise ValueError(f"Expected one cut from the helicopter window to the close-up near {near:g} seconds")
    return cuts[0]


def closeup(rows, near=24):
    """Separate broad brightness drift from changing detail. The cut has no same-shot predecessor."""
    cut = rufus_cut(rows, near)
    view = [r for r in rows if cut <= r["frame"] < cut + 60]
    ticks = [r["frame"] - cut for r in view]
    intervals = np.diff([*ticks, 60])
    if len(view) < 30 or min(intervals) <= 0 or max(intervals) > 4 or any(r["step"] > 15 for r in view[1:]):
        raise ValueError("Need continuous coverage of the first second after the cut")
    return ticks, view


def closeup_metrics(ticks, view):
    for label, prefix in (("rail", ""), ("right edge", "wall_")):
        levels = [r[prefix + "luma"] for r in view]
        grain = [r[prefix + "change"] for r in view[1:]]
        yield label, np.interp([0, 10, 20, 40, 55], ticks, levels), max(abs(np.diff(levels))), np.percentile(grain, 95)


def panel(rows, wall=False, near=24, *, beam=False):
    """Anchor the moving shot to the cut to Rufus. A fixed second can put the roof beam in the box."""
    cut = rufus_cut(rows, near)
    # Above the overhead lamp, then to its left over the rear window. Keep clear of the window trim.
    start, end, key = (147, 126, "wall_luma") if wall else (180, 144, "luma")
    if beam:
        start, end, key = 178, 153, "luma"
    first, stop = cut - start, cut - end
    region = [r for r in rows if first <= r["frame"] < stop]
    # Require samples across the panel's whole passage. A stalled film or half a panel can still
    # supply enough pairs for a percentile, while missing the part with the grain.
    ticks = [first - 1, *(r["frame"] for r in region), stop]
    if (
        len(region) * 2 < stop - first
        or max(np.diff(ticks)) > 4
        or any(r["step"] > 15 for r in region)
        or np.median([r[key] for r in region]) < 24
    ):
        raise ValueError("Need a continuous, visible cabin in the traced shot at gain 3")
    return region


def portrait_metrics(rows, first):
    ticks = [first, *(r["frame"] for r in rows), first + 90]
    gaps = np.diff(ticks)
    if len(rows) < 45 or min(gaps) <= 0 or max(gaps) > 4 or any(r["step"] > 15 for r in rows):
        raise ValueError("Need a continuous portrait without a cut")
    changes = [r["change"] for r in rows]
    if np.median(changes) <= 0 or np.median([r["luma"] for r in rows]) <= 20:
        raise ValueError("Frozen or dark portrait")
    return [np.median([r[k] for r in rows]) for k in ("luma", "detail", "change")] + [np.percentile(changes, 95)]


def party_report(folder):
    print("Portrait   Pairs   Median luma   Detail   Change   Change p95")
    for i, (name, (x, y, w, h)) in enumerate(PORTRAITS):
        start = 7 + i * 5
        # Estimate motion with context around the patch. Keep all measured pixels at 4K resolution.
        left, top = x - 96, y - 96
        pictures = frames(folder, start, start + 1.5)
        crops = ((k, t, p[top : top + 816, left : left + 816]) for k, t, p in pictures)
        rows = list(measure(crops, (96, 96, w, h)))
        stats = portrait_metrics(rows, start * 60)
        print(f"{name:10} {len(rows):4}    " + " ".join(f"{v:8.2f}" for v in stats))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--start", type=float, default=0)
    parser.add_argument("--end", type=float)
    area = parser.add_mutually_exclusive_group()
    area.add_argument("--box", type=lambda s: tuple(map(int, s.split(","))))
    area.add_argument("--helicopter", action="store_true")
    area.add_argument("--beam", action="store_true")
    area.add_argument("--party", action="store_true")
    area.add_argument("--rufus", action="store_true", help="Report first-second wall brightness and grain separately")
    parser.add_argument(
        "--cut-near", type=float, default=24, help="Centre of the two-second Rufus cut search (seconds)"
    )
    parser.add_argument("--csv", type=Path)
    parser.add_argument("--map", type=Path, help="Save every tile and frame index in an .npz file")
    args = parser.parse_args()
    if args.party:
        if args.csv or args.map or args.start or args.end is not None:
            parser.error("--party uses its own intervals and prints a summary only")
        cv2.setNumThreads(8)
        return party_report(args.folder)
    if args.helicopter:
        args.box = CEILING
    if args.beam:
        args.box = BEAM
    if args.rufus:
        args.box = RAIL
    if args.box:
        x, y, w, h = args.box
        if not (0 <= x < x + w <= 3840 and 0 <= y < y + h <= 2160):
            parser.error("Invalid box")
    cv2.setNumThreads(8)
    fields = [] if args.map else None
    wall = EDGE if args.rufus else WALL if args.helicopter else None
    rows = list(measure(frames(args.folder, args.start, args.end), args.box, fields, wall, args.rufus))
    if not rows:
        raise ValueError("Need at least two distinct screen pictures")
    if args.map:
        np.savez(args.map, frame=[r["frame"] for r in rows], change=fields)
    if args.csv:
        with args.csv.open("w", encoding="utf-8", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0]))
            writer.writeheader()
            writer.writerows(rows)
    print(f"{args.folder}  {len(rows)} pairs")
    if args.rufus:
        print("Mean video luma at ticks 0, 10, 20, 40, 55 after cut, largest adjacent step, p95 detail change")
        ticks, view = closeup(rows, args.cut_near)
        for label, levels, step, p95 in closeup_metrics(ticks, view):
            print(f"{label:10} " + " ".join(f"{v:.2f}" for v in levels) + f"   {step:.2f}   {p95:.2f}")
        seam = np.array([r["seam"] for r in view])
        if np.isfinite(seam).all() and max(abs(np.diff(seam))) <= 24:
            for key in ("seam", "tracked"):
                values = np.interp([0, 10, 20, 40, 55], ticks, [r[key] for r in view])
                print(f"{key:10} " + " ".join(f"{v:.2f}" for v in values))
        else:
            print("No continuous seam track. Fixed boxes can include camera motion.")
        return
    for r in sorted((r for r in rows if r["step"] <= 15), key=lambda r: -r["peak"])[:10]:
        print(f"{r['seconds']:.3f} s   {r['peak']:.2f} near {r['x']},{r['y']}   frame step {r['step']:.2f}")
    failed = []
    for name, box, key in [("ceiling", args.box, "change"), ("wall", WALL, "wall_change")]:
        if not box or (name == "wall" and not args.helicopter):
            continue
        cabin = args.helicopter or args.beam
        region = panel(rows, name == "wall", args.cut_near, beam=args.beam) if cabin else rows
        changes = [r[key] for r in region]
        p95 = np.percentile(changes, 95)
        label = name if args.helicopter else "beam" if args.beam else "box"
        print(f"{label} {box}, {len(region)} pairs from {region[0]['seconds']:.3f} s")
        print(f"Change median {np.median(changes):.2f}, p95 {p95:.2f}, peak {max(changes):.2f}")
        if cabin and p95 > CABIN_LIMIT:
            failed.append(label)
    if failed:
        raise SystemExit(
            f"Moving grain on the helicopter {' and '.join(failed)} (95th percentile over {CABIN_LIMIT:g})"
        )


if __name__ == "__main__":
    main()
