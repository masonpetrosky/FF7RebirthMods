"""The opening of a chapter under every lighting, the same moments side by side (shared analysis Python).

tools/chapter_tour.py record FOLDER CHAPTER [--rounds 20] [--settle 40] [--wait 2] [--cuts 40] [--quality]
                             [--modes game,pt] [--also NAME:TOGGLES ...] [--ini KEY=VALUE ...]
tools/chapter_tour.py opening FOLDER CHAPTER game|default|rt|pt [--cuts 6] [--frames 4] [--quality] [--set TOGGLE=VALUE]
tools/chapter_tour.py specks FOLDER... --cut N [--step cuts] [--box X0,Y0,X1,Y1] [--squares SIZE]
tools/chapter_tour.py sheet FOLDER OUT.png [--rounds 0-5] [--box X0,Y0,X1,Y1] [--width 480] [--gain 1]
tools/chapter_tour.py cuts FOLDER OUT.png [pt|rt] [--first 0] [--count 8] [--box X0,Y0,X1,Y1] [--width 480] [--gain 1]

record  starts the cleared game's save (build/test_saves/cleared_ship.sav), goes from its main menu through Chapter
        Selection into CHAPTER (its quest data kept, Easy) and films from its first shot on: --rounds times one 4K
        frame in each of MODES, --settle presents after each switch (40 are half a second), then the first two frames
        after each of the next --cuts camera cuts with path tracing and as many with ray tracing. A round is 165 MB, a
        cut 66 MB: delete a tour once it is judged. The log is the session's (FOLDER/ReShade.log), and how our scene did
        by it is printed last (scene_log.py). --modes films fewer of MODES, --also a mode of its own by the capturer's
        toggles ("whole:path_traced=1,gi=1,sun_scaled=0").
opening  one lighting from the load, including the first frame of each shot. About 800 MB at 4K with the defaults.
         Use --ini SECTION/KEY=VALUE for other parts of the add-on. As with record, the original settings go back.
         opening_request.json records the requested changes and add-on hash. Check the log for what actually ran.
specks   bright spots on one present missing from the next, by film.py's rule (over 0.05 PQ). --squares in output
         pixels also counts the two sets of squares away from their rims. The pixel count includes large flashes.
         Brightness and peak difference are in PQ x 1000. Check the same view in cuts first.
sheet   the rounds down, the modes across, in colour, with each picture's mean luminance (x 1000, 1 = 203 nits).
cuts    the frames of a cut's film: the cut's own frame, then the one after it.

It shows faces, hair and rooms that no fixed route covers, and the places where a mode goes wrong; what it shows wrong
is then taken apart with tools/drive.py or tools/cut_film.py. People move between the pictures of a round.
"""

import argparse
import hashlib
import itertools
import json
import sys
import time
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cabin_sweep
import check_cabin as cabin
import check_place
import drive
import film
import game
import scene_log

MODES = {
    "game": "enabled=0",
    "pt": "path_traced=1,gi=1,reflections=1",
    "rt": "path_traced=0,gi=1,reflections=1",
}
SAVE = cabin.ROOT / "build/test_saves/cleared_ship.sav"
CHAPTERS = 14
AT_ONCE = 11  # rounds in one sequence: the add-on reads 2,047 characters of a setting
LUMINANCE = np.array([0.2126, 0.7152, 0.0722], np.float32)


def to_chapter(chapter):
    """The menus from the cleared game's main menu into a chapter (drive.py's steps)."""
    down = [f"down*{chapter - 1}"] if chapter > 1 else []
    return {
        "system": ["wait=8", "up", "enter"],
        "selection": ["down*2", "enter"],
        "message": ["enter"],
        "chapter": [*down, "enter"],
        "quests": ["enter"],
        "easy": ["up", "enter"],
    }


def modes_of(args):
    modes = {name: MODES[name] for name in args.modes.split(",")}
    return modes | dict(also.split(":", 1) for also in args.also)


def record(args):
    if not 1 <= args.chapter <= CHAPTERS:
        raise ValueError(f"Chapters run from 1 to {CHAPTERS}")
    modes = modes_of(args)
    at_once = max(1, AT_ONCE * len(MODES) // len(modes))
    settings = cabin_sweep.lighting_settings("pt", args.quality)
    settings.update(
        CaptureKey=str(drive.CAPTURE_KEY), DumpFolder=str(args.folder.resolve()), CaptureSequence="none:1:1"
    )
    settings.update(dict(pair.split("=", 1) for pair in args.ini))
    rounds = [
        ";".join(f"r{i:02d}_{mode}:1:{args.settle}:{toggles}" for mode, toggles in modes.items())
        for i in range(args.rounds)
    ]

    def run(started):
        drive.still(args.folder, "menu")
        for name, steps in to_chapter(args.chapter).items():
            drive.carry_out(started, args.folder, name, steps)
        before = game.log_since(started).count(cabin.CUT)
        time.sleep(5)

        def shown(text):
            return check_place.CRASH in text or text.count(cabin.CUT) > before

        if not game.wait_for(started, shown, 180, "the chapter's first shot"):
            return False
        time.sleep(args.wait)
        for i in range(0, args.rounds, at_once):
            drive.capture(started, ";".join(rounds[i : i + at_once]))
        drive.still(args.folder, "after_rounds")
        for mode in ("pt", "rt") if args.cuts else ():
            drive.capture(started, f"cuts_{mode}:{2 * args.cuts}:1:cuts=2,{MODES[mode]}", limit=args.minutes * 60)
        drive.still(args.folder, "end")
        return check_place.CRASH not in game.log_since(started)

    done = check_place.replay(args.folder, SAVE, run, settings)
    if (log := args.folder / "ReShade.log").exists():
        print(scene_log.describe(args.folder.name, scene_log.read(log)))
    return done


def burst(folder, step, cut):
    """Only adjacent presents within one shot. Invalid or partial captures must not give a clean score."""
    meta, raw, size, times = film.load(folder, step)
    seq = film.cuts_of(folder, step)
    count = meta["count"]
    if (
        meta.get("every") != 1
        or meta.get("scale") != 1
        or meta.get("cuts", 0) < 2
        or len(seq) != count
        or meta.get("frames") != count
        or Path(raw).stat().st_size != count * size
        or any(a > b for a, b in itertools.pairwise(seq))
        or any(a[0] >= b[0] for a, b in itertools.pairwise(times))
    ):
        raise ValueError(f"{folder} needs complete consecutive full-size frames and their cut times")
    frames = [i for i, k in enumerate(seq) if k == cut]
    if len(frames) != meta["cuts"]:
        raise ValueError(f"{folder} has {len(frames)} of {meta['cuts']} presents for cut {cut}")
    return meta, raw, size, times, frames


def note_opening(args, sequence):
    """Identify the precise test build and inputs, including unpublished shader variants with the same commit."""
    addon = Path(game.GAME_DIR) / "FF7RebirthMods.addon64"
    request = dict(
        chapter=args.chapter,
        mode=args.mode,
        quality=args.quality,
        ini=args.ini,
        sequence=sequence,
        addon_sha256=hashlib.sha256(addon.read_bytes()).hexdigest(),
    )
    with (args.folder / "opening_request.json").open("x", encoding="utf-8") as out:
        json.dump(request, out, indent=2)
        out.write("\n")


def opening(args):
    """Arm the recorder during the load, before the first visible shot."""
    if not (1 <= args.chapter <= CHAPTERS and args.frames >= 2 and args.cuts > 0 and args.minutes > 0):
        raise ValueError("Need a chapter from 1 to 14, at least two frames, a positive cut count and time limit")
    # The recorder starts with the first evaluation of RR. For the control, turn the lighting off in the
    # capture step itself. Starting with it off leaves the capture key inactive.
    if args.mode == "game" and args.quality:
        raise ValueError("Quality is a traced lighting preset")
    settings = cabin_sweep.lighting_settings("default" if args.mode == "game" else args.mode, args.quality)
    settings.update(dict(pair.split("=", 1) for pair in args.ini))
    settings.update(
        CaptureKey=str(drive.CAPTURE_KEY), DumpFolder=str(args.folder.resolve()), CaptureSequence="none:1:1"
    )
    own = [f"cuts={args.frames}", *args.set]
    if args.mode == "game":
        own.append("enabled=0")
    total = args.frames * args.cuts
    sequence = f"cuts:{total}:1:{','.join(own)}"

    def run(started):
        note_opening(args, sequence)
        for name, steps in to_chapter(args.chapter).items():
            drive.carry_out(started, args.folder, name, steps)
        before = len(game.log_since(started))
        drive.in_front()
        drive.capture(started, sequence, limit=60 * args.minutes)
        text = game.log_since(started)
        if "Frame capture step written: cuts (" not in text[before:]:
            return False
        if args.mode == "game":
            # The recorder restores the initial lighting after the last captured present, before the disk write.
            first = text.find(check_place.LIGHTING_CHANGE, before)
            if first < 0 or not text.startswith(check_place.LIGHTING_OFF, first):
                return False
            restored = text.find(check_place.LIGHTING_CHANGE, first + 1)
            return check_place.healthy(text[: restored if restored >= 0 else None], first, game_lighting=True)
        return check_place.healthy(text, before)

    if not check_place.replay(args.folder, SAVE, run, settings):
        return False
    meta, _, _, times, _ = burst(args.folder, "cuts", args.cuts)
    print(f"{meta['width']}x{meta['height']} {meta['color_space']}, {len(times)} frames from {times[0][1]}")
    return len(times) == total and film.cuts_of(args.folder, "cuts") == [i // args.frames + 1 for i in range(total)]


def count_spots(pq, other, origin, squares=0):
    """Count bright spots that disappear by the next present. On squares leave a small rim out of both samples."""
    from scipy import ndimage

    x, y = origin
    delta = pq - ndimage.maximum_filter(other, size=2 * film.SPECK_REACH + 1)
    rows, cols = film.speck_tops(delta, 0.05)
    result = [len(rows)]
    if squares:
        if squares < 13:
            raise ValueError("Squares must be wider than the two 6-pixel rims")
        yy, xx = y + rows, x + cols
        inside = (xx % squares >= 6) & (xx % squares < squares - 6) & (yy % squares >= 6) & (yy % squares < squares - 6)
        parity = (xx // squares + yy // squares) % 2
        result.extend(int(np.sum(inside & (parity == bit))) for bit in (0, 1))
    # A blur can turn small dots into much brighter patches too large to qualify as spots.
    return result, int(np.count_nonzero(delta > 0.05)), float(np.max(delta))


def specks(args):
    reference = None
    for folder in args.folders:
        meta, raw, size, times, frames = burst(folder, args.step, args.cut)
        view = (meta["width"], meta["height"], meta.get("crop"), meta["color_space"])
        if reference is not None and view != reference:
            raise ValueError("Films differ in size, crop or colour space")
        reference = view
        box = box_of(args, meta)
        x, y = box[:2]
        x0, y0 = (meta.get("crop") or (0, 0))[:2]
        first = frames[0]
        print(f"{folder} cut {args.cut} at {times[first][1]}, box {box}")
        print("  frame   PQ x1000   pixels >50   peak rise   spots" + ("    even     odd" if args.squares else ""))
        last = None
        for i in frames:
            rgb = film.frame(meta, raw, size, i, box)
            current = film.luminance_pq(rgb)
            if last is not None:
                scores, pixels, peak = count_spots(last, current, (x0 + x, y0 + y), args.squares)
                print(
                    f"  {i - first - 1:5}   {last.mean() * 1000:8.1f}   {pixels:10}   {peak * 1000:9.1f}"
                    + "".join(f"{n:8}" for n in scores)
                )
            last = current
    return True


def box_of(args, meta):
    if not args.box:
        return 0, 0, meta["width"], meta["height"]
    return tuple(int(v) for v in args.box.split(","))


def cell(rgb, box, width, gain, caption):
    x0, y0, x1, y1 = box
    part = rgb[y0:y1, x0:x1, :3].astype(np.float32)
    mean = 1000 * float((part @ LUMINANCE).mean())
    height = max(1, round(width * (y1 - y0) / (x1 - x0)))
    part = cv2.resize(part, (width, height), interpolation=cv2.INTER_AREA if width < x1 - x0 else cv2.INTER_NEAREST)
    part = np.clip(part * gain, 1e-8, None)
    shown = np.where(part <= 0.0031308, part * 12.92, 1.055 * part ** (1 / 2.4) - 0.055)
    picture = (np.clip(shown, 0, 1) * 255 + 0.5).astype(np.uint8)[..., ::-1].copy()
    for thickness, colour in ((3, (0, 0, 0)), (1, (255, 255, 255))):
        cv2.putText(picture, f"{caption}  {mean:.0f}", (6, 16), cv2.FONT_HERSHEY_SIMPLEX, 0.48, colour, thickness)
    return picture


def sheet(args):
    first, _, last = args.rounds.partition("-")
    rows = []
    for i in range(int(first), int(last or first) + 1):
        filmed = [path.stem[4:] for path in args.folder.glob(f"r{i:02d}_*.json")]
        if not filmed:
            break
        row = []
        for mode in [*(m for m in MODES if m in filmed), *sorted(set(filmed) - set(MODES))]:
            meta, raw, size, _ = film.load(args.folder, f"r{i:02d}_{mode}")
            rgb = film.frame(meta, raw, size, 0)
            row.append(cell(rgb, box_of(args, meta), args.width, args.gain, f"{i} {mode}"))
        rows.append(np.hstack(row))
    cv2.imwrite(str(args.out), np.vstack(rows))
    print(args.out, len(rows), "rounds")
    return True


def cuts(args):
    step = f"cuts_{args.mode}" if args.mode else "cuts"
    meta, raw, size, _ = film.load(args.folder, step)
    held = {}
    for i, count in enumerate(film.cuts_of(args.folder, step)):
        held.setdefault(count, []).append(i)
    shown = list(held.items())[args.first : args.first + args.count]
    pairs = []
    for count, frames in shown:
        cells = [
            cell(film.frame(meta, raw, size, i), box_of(args, meta), args.width, args.gain, f"cut {count} +{k}")
            for k, i in enumerate(frames[:2])
        ]
        pairs.append(np.hstack(cells + [np.zeros_like(cells[0])] * (2 - len(cells))))
    if not pairs:
        raise ValueError("No cuts selected")
    if len(pairs) > 1 and len(pairs) % 2:
        pairs.append(np.zeros_like(pairs[0]))
    if not cv2.imwrite(str(args.out), np.vstack([np.hstack(pairs[i : i + 2]) for i in range(0, len(pairs), 2)])):
        raise OSError(f"Could not write {args.out}")
    print(args.out, len(shown), "of", len(held), "cuts")
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("folder", type=Path)
    one.add_argument("chapter", type=int)
    one.add_argument("--rounds", type=int, default=20)
    one.add_argument("--settle", type=int, default=40)
    one.add_argument("--wait", type=float, default=2.0)
    one.add_argument("--cuts", type=int, default=40)
    one.add_argument("--minutes", type=float, default=1.5, help="for each film of cuts, at most")
    one.add_argument("--quality", action="store_true")
    one.add_argument("--modes", default=",".join(MODES))
    one.add_argument("--also", nargs="*", action="extend", default=[], metavar="NAME:TOGGLES")
    one.add_argument("--ini", nargs="*", action="extend", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("opening")
    one.add_argument("folder", type=Path)
    one.add_argument("chapter", type=int)
    one.add_argument("mode", choices=("game", "default", "rt", "pt"))
    one.add_argument("--quality", action="store_true")
    one.add_argument("--cuts", type=int, default=6)
    one.add_argument("--frames", type=int, default=4)
    one.add_argument("--minutes", type=float, default=1.5)
    one.add_argument("--set", action="append", default=[], metavar="TOGGLE=VALUE")
    one.add_argument("--ini", action="append", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("specks")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--step", default="cuts")
    one.add_argument("--cut", type=int, required=True)
    one.add_argument("--box", default="")
    one.add_argument("--squares", type=int, default=0)
    for name in ("sheet", "cuts"):
        one = commands.add_parser(name)
        one.add_argument("folder", type=Path)
        one.add_argument("out", type=Path)
        if name == "sheet":
            one.add_argument("--rounds", default="0-5")
        else:
            one.add_argument("mode", nargs="?", choices=("pt", "rt"))
            one.add_argument("--first", type=int, default=0)
            one.add_argument("--count", type=int, default=8)
        one.add_argument("--box", default="")
        one.add_argument("--width", type=int, default=480)
        one.add_argument("--gain", type=float, default=1.0)
    args = parser.parse_args()
    return (
        0
        if {"record": record, "opening": opening, "specks": specks, "sheet": sheet, "cuts": cuts}[args.command](args)
        else 1
    )


if __name__ == "__main__":
    sys.exit(main())
