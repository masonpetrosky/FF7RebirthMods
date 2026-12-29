"""Measure fine detail that changes between distinct pictures of a compare_film recording.

    python tools/moving_grain.py FOLDER [--start S --end S] [--box X,Y,W,H] [--csv FILE] [--map FILE.npz]
    python tools/moving_grain.py FOLDER --helicopter [--start 20 --end 26]

Each score is a mean absolute change in 8-bit video luma codes after motion compensation
and removal of the local mean. The peak is the worst 3 by 3 neighbourhood of 48-pixel
tiles, by its median tile. Inspect the reported places at full size. Disocclusion, subtitles,
fine moving textures and independently moving layers can change detail too. The CSV and map include
camera cuts. --helicopter checks Chapter 14's ceiling and rear wall in a 4K compare_film.py recording with --gain 3.
"""

import argparse
import csv
import subprocess
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np

TILE = 48
SCALE = 8
CEILING = (1710, 680, 145, 60)
WALL = (1560, 800, 150, 42)
# Four rays gave 0.51 to 0.55 in both panels. Two left a visible moving patch over the window at 1.48.
CABIN_LIMIT = 1.0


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


def measure(pictures, box=None, fields=None, wall=None):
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


def panel(rows, wall=False):
    """Anchor the moving shot to the cut to Rufus. A fixed second can put the roof beam in the box."""
    cuts = [r["frame"] for r in rows if 23 <= r["seconds"] <= 25 and r["step"] > 15]
    if len(cuts) != 1:
        raise ValueError("Expected the cut from the helicopter window to the close-up near 24 seconds")
    # Above the overhead lamp, then to its left over the rear window. Keep clear of the window trim.
    start, end, key = (147, 126, "wall_luma") if wall else (180, 144, "luma")
    first, stop = cuts[0] - start, cuts[0] - end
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--start", type=float, default=0)
    parser.add_argument("--end", type=float)
    area = parser.add_mutually_exclusive_group()
    area.add_argument("--box", type=lambda s: tuple(map(int, s.split(","))))
    area.add_argument("--helicopter", action="store_true")
    parser.add_argument("--csv", type=Path)
    parser.add_argument("--map", type=Path, help="Save every tile and frame index in an .npz file")
    args = parser.parse_args()
    if args.helicopter:
        args.box = CEILING
    if args.box:
        x, y, w, h = args.box
        if not (0 <= x < x + w <= 3840 and 0 <= y < y + h <= 2160):
            parser.error("Invalid box")
    cv2.setNumThreads(8)
    fields = [] if args.map else None
    rows = list(measure(frames(args.folder, args.start, args.end), args.box, fields, WALL if args.helicopter else None))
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
    for r in sorted((r for r in rows if r["step"] <= 15), key=lambda r: -r["peak"])[:10]:
        print(f"{r['seconds']:.3f} s   {r['peak']:.2f} near {r['x']},{r['y']}   frame step {r['step']:.2f}")
    failed = []
    for name, box, key in [("ceiling", args.box, "change"), ("wall", WALL, "wall_change")]:
        if not box or (name == "wall" and not args.helicopter):
            continue
        region = panel(rows, name == "wall") if args.helicopter else rows
        changes = [r[key] for r in region]
        p95 = np.percentile(changes, 95)
        label = name if args.helicopter else "box"
        print(f"{label} {box}, {len(region)} pairs from {region[0]['seconds']:.3f} s")
        print(f"Change median {np.median(changes):.2f}, p95 {p95:.2f}, peak {max(changes):.2f}")
        if args.helicopter and p95 > CABIN_LIMIT:
            failed.append(name)
    if failed:
        raise SystemExit(f"Moving grain on the helicopter {' and '.join(failed)} (95th percentile over {CABIN_LIMIT:g})")


if __name__ == "__main__":
    main()
