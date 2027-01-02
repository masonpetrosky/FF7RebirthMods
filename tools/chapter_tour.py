"""The opening of a chapter under every lighting, the same moments side by side (shared analysis Python).

tools/chapter_tour.py record FOLDER CHAPTER [--rounds 20] [--frames 1] [--settle 40] [--wait 2] [--cuts 40] [--quality]
                             [--modes game,pt] [--also NAME:TOGGLES ...] [--ini KEY=VALUE ...]
tools/chapter_tour.py opening FOLDER CHAPTER game|default|rt|pt [--cuts 6] [--frames 4] [--quality] [--set TOGGLE=VALUE]
                             [--addon BUILD] [--device-profile FILE]
tools/chapter_tour.py specks FOLDER... --cut N [--step cuts] [--box X0,Y0,X1,Y1] [--squares SIZE] [--distinct] [--patches]
tools/chapter_tour.py inn FOLDER... [--bevel] [--check-edge]
tools/chapter_tour.py grain FOLDER... --out OUT.png [--worst 6]
tools/chapter_tour.py dots FOLDER... --out OUT.png [--worst 6] [--game]
tools/chapter_tour.py faces FOLDER... --out OUT.png [--worst 10] [--first 0] [--count 16]
tools/chapter_tour.py sheet FOLDER OUT.png [--rounds 0-5] [--box X0,Y0,X1,Y1] [--width 480] [--gain 1]
tools/chapter_tour.py cuts FOLDER OUT.png [pt|rt] [--first 0] [--count 8] [--box X0,Y0,X1,Y1] [--width 480] [--gain 1]

record  starts the cleared game's save (build/test_saves/cleared_ship.sav), goes from its main menu through Chapter
        Selection into CHAPTER (its quest data kept, Easy) and films from its first shot on: --rounds times --frames
        4K frames on end in each of MODES, --settle presents after each switch (40 are half a second), then the first two frames
        after each of the next --cuts camera cuts with path tracing and as many with ray tracing. A round is 165 MB, a
        cut 66 MB: delete a tour once it is judged. The log is the session's (FOLDER/ReShade.log), and how our scene did
        by it is printed last (scene_log.py). --modes films fewer of MODES, --also a mode of its own by the capturer's
        toggles ("whole:path_traced=1,gi=1,sun_scaled=0").
opening  one lighting from the load, including the first frame of each shot. About 800 MB at 4K with the defaults.
         Use --ini SECTION/KEY=VALUE for other parts of the add-on. As with record, the original settings go back.
         opening_request.json records the requested changes, add-on hash and optional device profile hash.
         Check the log for what actually ran.
inn      Chapter 2 at 4K HDR. Follow the door groove in shot 5 and sample the hair in shot 6. Check framing
         with cuts first. For 32 presents per shot, opening --frames 32 --set x0=2304 --set y0=630 --set y1=1200
         saves just the area around both. Only compare the first four hair samples before the head leaves the box.
         With game lighting use --bevel to follow the bright lip next to the shallow groove. Compare the door at
         matching elapsed times. At the game's higher frame rate use --frames 64 to cover the same camera move.
         The edge column measures the left panel near its jamb, where a flash can miss both panel samples.
         --check-edge requires at least 32 presents and fails for any adjacent edge rise over 25%.
         This catches the delayed flash. Review gradual dimming and the hair separately.
specks   bright spots on one present missing from the next, by film.py's rule (over 0.05 PQ). --squares in output
         pixels also reports spots, area, peak rise and mean nits away from the rims of each set of squares.
         The means catch a shift across the floor even when the spot count improves. Pixel counts include large flashes.
         --distinct groups consecutive identical PQ crops under the first present of each run. The two indices
         show which presents were compared. An entirely repeated crop cannot tell us how the shot changed.
         --patches adds mean nits in the box on both frames and the largest fading patch over 0.05 PQ. Include
         diagonal neighbours. Report the top-left pixel of its bounding box in output coordinates and its area in
         pixels. With five frames, compare the first and the largest signed departure with frame five in linear
         light. Motion counts too. Peak difference is in PQ x 1000. Check the same view in cuts first.
grain   what a small sheet hides: noise in hair and cloth, which the game's motion blur draws out into streaks across the
        strands (Cloud and Aerith turning in Chapter 10's plane, 2026-12-29: 28 and 23%, where clean pictures have 4 to
        16). In every 64-pixel square, the way its finest detail runs against that of the shapes round it; a picture's
        score is the share of its textured squares where the two lie over 30 degrees apart. Prints the worst pictures and
        writes the worst place of each at full size, lit alike: look at them before calling a film good. Stairs, water and
        letters score too.
dots    lone bright dots, as a ray's rare find leaves them: a pixel or two over twice as bright as all that lies three to
        five pixels off. By mode, the game's own pictures being the measure (stars, sparks and rivets are dots too), and
        the thickest places of the worst pictures at twice their size; --game shows the game's own among them.
faces   every face over 150 pixels high (OpenCV's YuNet, Documents/Tools/Python/models): how light its skin is, how much
        of it is past twice the picture's white, one side against the other. Writes them brightest first, all lit alike.
sheet   the rounds down, the modes across, in colour, with mean scRGB luminance x 1000 (1000 = 80 nits).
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
from measurements import scene_log

MODES = {
    "game": "enabled=0",
    "pt": "path_traced=1,gi=1,reflections=1",
    "rt": "path_traced=0,gi=1,reflections=1",
}
SAVE = cabin.ROOT / "build/test_saves/cleared_ship.sav"
CHAPTERS = 14
AT_ONCE = 11  # rounds in one sequence: the add-on reads 2,047 characters of a setting
LUMINANCE = np.array([0.2126, 0.7152, 0.0722], np.float32)
SCRGB_NITS = 80.0


def luminance_nits(rgb):
    """film.frame decodes HDR into linear scRGB. The game's paper white is a separate setting."""
    return (rgb[..., :3].astype(np.float32, copy=False) @ LUMINANCE) * SCRGB_NITS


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
        ";".join(f"r{i:02d}_{mode}:{args.frames}:{args.settle}:{toggles}" for mode, toggles in modes.items())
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
    if args.device_profile:
        request["device_profile_sha256"] = hashlib.sha256(args.device_profile.read_bytes()).hexdigest()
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

    if not check_place.replay(args.folder, SAVE, run, settings, addon=args.addon, device_profile=args.device_profile):
        return False
    meta, _, _, times, _ = burst(args.folder, "cuts", args.cuts)
    print(f"{meta['width']}x{meta['height']} {meta['color_space']}, {len(times)} frames from {times[0][1]}")
    return len(times) == total and film.cuts_of(args.folder, "cuts") == [i // args.frames + 1 for i in range(total)]


def square_sides(x, y, squares):
    """Label the two sets of test squares in output coordinates. Leave both 6-pixel rims out."""
    if squares < 13:
        raise ValueError("Squares must be wider than the two 6-pixel rims")
    inside = (x % squares >= 6) & (x % squares < squares - 6) & (y % squares >= 6) & (y % squares < squares - 6)
    return np.where(inside, (x // squares + y // squares) % 2, -1)


def square_means(pq, origin, squares):
    """Mean linear luminance on the same pixels as the split spot counts."""
    from frame_capture import pq_decode_nits

    y, x = np.ogrid[: pq.shape[0], : pq.shape[1]]
    side = square_sides(x + origin[0], y + origin[1], squares)
    light = pq_decode_nits(pq)
    return [float(light[side == bit].mean()) if np.any(side == bit) else float("nan") for bit in (0, 1)]


def disappearing(pq, other):
    from scipy import ndimage

    return pq - ndimage.maximum_filter(other, size=2 * film.SPECK_REACH + 1)


def largest_patch(delta, origin):
    """Area and box origin of the largest connected change, including patches too large to count as dots."""
    from scipy import ndimage

    labels, count = ndimage.label(delta > 0.05, structure=np.ones((3, 3), dtype=bool))
    if not count:
        return 0, None
    sizes = np.bincount(labels.ravel())[1:]
    i = int(sizes.argmax())
    rows, cols = ndimage.find_objects(labels == i + 1, max_label=1)[0]
    return int(sizes[i]), (origin[0] + cols.start, origin[1] + rows.start)


def count_spots(pq, other, origin, squares=0):
    """Count bright spots that disappear by the next present. On squares leave a small rim out of both samples."""
    return spot_counts(disappearing(pq, other), origin, squares)


def spot_counts(delta, origin, squares):
    # Locate connected spots before splitting. A square's rim must not cut a large patch into "spots".
    tops = film.speck_tops(delta, 0.05)
    spots = [len(tops[0])]
    samples = [delta]
    if squares:
        y, x = np.ogrid[: delta.shape[0], : delta.shape[1]]
        side = square_sides(x + origin[0], y + origin[1], squares)
        for bit in (0, 1):
            spots.append(int(np.count_nonzero(side[tops] == bit)))
            samples.append(delta[side == bit])
    # A blur can turn small dots into much brighter patches too large to qualify as spots.
    pixels = [int(np.count_nonzero(v > 0.05)) for v in samples]
    peak = [float(np.max(v)) if v.size else float("nan") for v in samples]
    bright = [int(np.count_nonzero(v > 0.10)) for v in samples]
    return spots, pixels, peak, bright


def distinct_frames(samples):
    """Keep the first present of each run. Do not discard a genuine return to an earlier image."""
    last = None
    changed = False
    for index, pq in samples:
        if last is not None:
            if np.array_equal(pq, last):
                continue
            changed = True
        last = pq
        yield index, pq
    if not changed:
        raise ValueError("No change of luminance in the selected crop")


def cut_drift(levels):
    """First and worst changes from frame five in percent. Keep the original present index and the sign."""
    if len(levels) < 5 or levels[4][1] <= 0 or any(not np.isfinite(v) for _, v in levels[:5]):
        return None
    changes = [(i, 100 * (value / levels[4][1] - 1)) for i, value in levels[:4]]
    index, worst = max(changes, key=lambda pair: abs(pair[1]))
    return changes[0][1], index, worst


def specks(args):
    from frame_capture import pq_decode_nits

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
        parity = "    even     odd" if args.squares else ""
        nits = "    nits even      odd   next even      odd" if args.squares else ""
        areas = "   px>50 even     odd  peak even     odd" if args.squares else ""
        if args.patches:
            areas += "  box nits     next    largest    x,y"
        print(f"  frame   next   PQ x1000   pixels >50   peak rise   spots{parity}  px>100{parity}{nits}{areas}")
        samples = ((i - first, film.luminance_pq(film.frame(meta, raw, size, i, box))) for i in frames)
        means = []
        for (prev, last), (index, current) in itertools.pairwise(distinct_frames(samples) if args.distinct else samples):
            origin = (x0 + x, y0 + y)
            delta = disappearing(last, current)
            scores, pixels, peak, bright = spot_counts(delta, origin, args.squares)
            levels = ""
            if args.squares:
                for pq in (last, current):
                    even, odd = square_means(pq, origin, args.squares)
                    levels += f"  {even:10.3f} {odd:8.3f}"
                levels += f"  {pixels[1]:11}{pixels[2]:8}  {peak[1] * 1000:9.1f}{peak[2] * 1000:8.1f}"
            if args.patches:
                count, corner = largest_patch(delta, origin)
                xy = f"{corner[0]},{corner[1]}" if corner else "-"
                if not means:
                    means.append((prev, float(pq_decode_nits(last).mean())))
                means.append((index, float(pq_decode_nits(current).mean())))
                levels += f"  {means[-2][1]:8.3f} {means[-1][1]:8.3f} {count:10}    {xy}"
            print(
                f"  {prev:5} {index:6}   {last.mean() * 1000:8.1f}   {pixels[0]:10}   {peak[0] * 1000:9.1f}"
                + "".join(f"{n:8}" for n in scores + bright)
                + levels
            )
        if (drift := cut_drift(means)) is not None:
            start, where, worst = drift
            print(
                f"  Box brightness relative to frame five (present {means[4][0]}), first {start:+.2f}%,"
                f" worst {worst:+.2f}% at present {where}"
            )
    return True


def inn_patch(meta, box):
    x, y, right, bottom = meta.get("crop") or (0, 0, meta["width"], meta["height"])
    if (right - x, bottom - y) != (meta["width"], meta["height"]) or meta["color_space"] != "hdr10_pq":
        raise ValueError("Expected native HDR10 pixels")
    a, b, c, d = box
    if not (x <= a < c <= right == 3840 and y <= b < d <= bottom <= 2160):
        raise ValueError(f"Expected a 4K capture including {box} and the right edge")
    return a - x, b - y, c - x, d - y


def door_panel(light, previous, bevel=False):
    """Find the dark vertical groove again and sample the panel to its right, away from the title."""
    cols = np.median(light, axis=0)
    if previous < 12 or previous + 12 >= len(cols):
        raise ValueError("Door search outside strip")
    peak = None
    if bevel:
        # Game lighting leaves both sides of the groove almost equally bright. The lip to its left
        # is distinct. Locate it first so the search cannot jump to the other side of that lip.
        if previous < 24:
            raise ValueError("Bevel search outside strip")
        peak = int(np.argmax(cols[previous - 24 : previous + 1])) + previous - 24
        groove = peak + 8 + int(np.argmin(cols[peak + 8 : peak + 17]))
    else:
        groove = int(np.argmin(cols[previous - 12 : previous + 13])) + previous - 12
    if abs(groove - previous) >= 12 or groove < 36 or groove + 32 > len(cols):
        raise ValueError("Lost the door groove at the edge of the search")
    panel = float(np.median(light[:, groove + 18 : groove + 32]))
    if peak is not None and (peak in (previous - 24, previous) or not cols[peak] > 1.3 * panel):
        raise ValueError("No distinct bevel beside the panel")
    if not 0 <= cols[groove] < (0.95 if bevel else 0.7) * panel:
        raise ValueError("No distinct groove beside the panel")
    left = float(np.median(light[:, groove - 36 : groove - 22]))
    return groove, panel, left


def jamb_light(light, groove):
    """Stay inside the left panel, 61–70 pixels from the groove. The next ten can include the trim."""
    if groove < 70 or groove >= light.shape[1]:
        raise ValueError("Jamb outside door strip")
    return float(np.median(light[:, groove - 70 : groove - 60]))


def hair_sample(rgb):
    channels = np.median(rgb, axis=(0, 1))
    if not channels.sum() > 0:
        raise ValueError("No light in the hair sample")
    return float(np.median(luminance_nits(rgb))), float(100 * channels[1] / channels.sum())


def edge_rise(values):
    """Index and ratio of the greatest consecutive increase, independent of a slow change in exposure."""
    if len(values) < 2 or not all(np.isfinite(x) and x > 0 for x in values):
        raise ValueError("Need at least two lit edge samples")
    ratios = [b / a for a, b in itertools.pairwise(values)]
    i = int(np.argmax(ratios))
    return i + 1, ratios[i]


def inn(args):
    ok = True
    for folder in args.folders:
        m, raw, size, times, frames = burst(folder, "cuts", 5)
        strip = inn_patch(m, (3570, 680, 3840, 760))
        groove = 3760 - 3570
        door = []
        for i in frames:
            light = luminance_nits(film.frame(m, raw, size, i, strip))
            groove, panel, left = door_panel(light, groove, args.bevel)
            elapsed = (times[i][0] - times[frames[0]][0]) * 1000 / m["qpc_frequency"]
            door.append((elapsed, groove + 3570, panel, left, jamb_light(light, groove)))
        m, raw, size, _, frames = burst(folder, "cuts", 6)
        patch = inn_patch(m, (2400, 943, 2770, 1144))
        print(f"{folder}  shot 5 door            shot 6 fixed hair box")
        print("frame  door ms   groove x   right nits   left nits   edge nits    hair nits   green share")
        for n, ((ms, x, nits, left, edge), i) in enumerate(zip(door, frames, strict=True)):
            line = f"{n:5} {ms:8.1f} {x:10} {nits:12.3f} {left:11.3f} {edge:11.3f}"
            if n < 4:
                med, green = hair_sample(film.frame(m, raw, size, i, patch))
                line += f" {med:14.2f} {green:12.2f}%"
            print(line)
        if args.check_edge:
            if len(door) < 32:
                raise ValueError("Need at least 32 presents to check the jamb")
            index, ratio = edge_rise([row[-1] for row in door])
            passed = ratio <= 1.25
            ok = ok and passed
            print(f"{folder} jamb {'PASS' if passed else 'FAIL'}  peak ratio {ratio:.3f} at frame {index}")
    return ok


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


def runs(picture, over, first=0.0):
    """The way a picture's shapes run at each point (radians), and how clearly (0 to 1), as a mean over `over` pixels."""
    if first:
        picture = cv2.GaussianBlur(picture, (0, 0), first)
    across, down = cv2.Sobel(picture, cv2.CV_32F, 1, 0), cv2.Sobel(picture, cv2.CV_32F, 0, 1)
    xx, yy, xy = (cv2.GaussianBlur(a, (0, 0), over) for a in (across * across, down * down, across * down))
    return 0.5 * np.arctan2(2 * xy, xx - yy), np.sqrt((xx - yy) ** 2 + 4 * xy**2) / (xx + yy + 1e-9)


def grain_of(rgb):
    """The share of a picture's textured squares whose finest detail runs across its shapes, and where most of them are."""
    light = np.log2(luminance_nits(rgb) + 0.05)
    fine, clear = runs(light, 16)
    shape, _ = runs(light, 32, 8)
    apart = np.abs((fine - shape + np.pi / 2) % np.pi - np.pi / 2)
    detail = light - cv2.GaussianBlur(light, (0, 0), 2)
    detail = np.sqrt(cv2.GaussianBlur(detail * detail, (0, 0), 16))
    at = np.s_[32::64, 32::64]
    textured = (detail[at] > 0.03) & (light[at] > np.log2(0.35))
    odd = textured & (apart[at] > np.radians(30)) & (clear[at] > 0.45)
    thick = cv2.blur(odd.astype(np.float32), (15, 9), borderType=cv2.BORDER_CONSTANT)
    row, column = np.unravel_index(int(np.argmax(thick)), thick.shape)
    return odd.sum() / max(int(textured.sum()), 1), (int(column) * 64 + 32, int(row) * 64 + 32)


def grain_in(place):
    meta, raw, size, _ = film.load(*place)
    rgb = film.frame(meta, raw, size, 0)
    share, (x, y) = grain_of(rgb)
    height, width = rgb.shape[:2]
    x0, y0 = min(max(x - 480, 0), max(width - 960, 0)), min(max(y - 288, 0), max(height - 576, 0))
    part = rgb[y0 : y0 + 576, x0 : x0 + 960].astype(np.float32)
    gain = 0.5 / max(float(np.percentile(part @ LUMINANCE, 90)), 1e-4)
    name = f"{place[0].name} {place[1]}  {100 * share:.0f}%"
    return share, name, (x, y), cell(part, (0, 0, part.shape[1], part.shape[0]), 960, gain, name)


def grain(args):
    from concurrent.futures import ThreadPoolExecutor

    places = [(folder, path.stem) for folder in args.folders for path in sorted(folder.glob("r[0-9][0-9]_*.json"))]
    if not places:
        raise ValueError("No rounds in these folders")
    with ThreadPoolExecutor(4) as pool:
        found = sorted(pool.map(grain_in, places), key=lambda one: -one[0])
    for _, name, at, _ in found[: args.worst]:
        print(f"  {name} round {at}")
    shares = [100 * one[0] for one in found]
    print(f"{len(found)} pictures: median {np.median(shares):.1f}%, worst {shares[0]:.1f}%")
    shown = [one[3] for one in found[: args.worst]]
    shown += [np.zeros_like(shown[0])] * (len(shown) % 2)
    if not cv2.imwrite(str(args.out), np.vstack([np.hstack(shown[i : i + 2]) for i in range(0, len(shown), 2)])):
        raise OSError(f"Could not write {args.out}")
    print(args.out)
    return True


def dots_of(rgb):
    """The lone bright dots of a picture (over 2 nits and twice all that lies three to five pixels off): (x, y) of each."""
    nits = luminance_nits(rgb)
    ring = np.ones((11, 11), np.uint8)
    ring[3:8, 3:8] = 0
    apart = (nits > 2) & (nits > 2 * cv2.dilate(nits, ring)) & (nits >= cv2.dilate(nits, np.ones((5, 5), np.uint8)))
    rows, columns = np.nonzero(apart)
    return np.stack([columns, rows], axis=1)


def dots_in(place):
    meta, raw, size, _ = film.load(*place)
    rgb = film.frame(meta, raw, size, 0)
    found = dots_of(rgb)
    height, width = rgb.shape[:2]
    many = np.zeros((height // 64 + 1, width // 64 + 1), np.float32)
    np.add.at(many, (found[:, 1] // 64, found[:, 0] // 64), 1)
    thick = cv2.blur(many, (7, 5), borderType=cv2.BORDER_CONSTANT)
    row, column = np.unravel_index(int(np.argmax(thick)), thick.shape)
    x, y = int(column) * 64 + 32, int(row) * 64 + 32
    x0, y0 = min(max(x - 240, 0), width - 480), min(max(y - 144, 0), height - 288)
    part = rgb[y0 : y0 + 288, x0 : x0 + 480].astype(np.float32)
    gain = 0.5 / max(float(np.percentile(part @ LUMINANCE, 95)), 1e-4)
    name = f"{place[0].name} {place[1]}  {len(found)} dots"
    return len(found), name, (x, y), cell(part, (0, 0, 480, 288), 960, gain, name)


def dots(args):
    from concurrent.futures import ThreadPoolExecutor

    places = [(folder, path.stem) for folder in args.folders for path in sorted(folder.glob("r[0-9][0-9]_*.json"))]
    if not places:
        raise ValueError("No rounds in these folders")
    with ThreadPoolExecutor(4) as pool:
        found = sorted(pool.map(dots_in, places), key=lambda one: -one[0])
    for mode in sorted({name.split()[1].partition("_")[2] for _, name, *_ in found}):
        some = [one[0] for one in found if one[1].split()[1].partition("_")[2] == mode]
        print(f"{mode}: {len(some)} pictures, median {np.median(some):.0f} dots, the most {max(some)}")
    ours = [one for one in found if args.game or not one[1].split()[1].endswith("_game")]
    for _, name, at, _ in ours[: args.worst]:
        print(f"  {name} round {at}")
    shown = [one[3] for one in ours[: args.worst]]
    shown += [np.zeros_like(shown[0])] * (len(shown) % 2)
    if not cv2.imwrite(str(args.out), np.vstack([np.hstack(shown[i : i + 2]) for i in range(0, len(shown), 2)])):
        raise OSError(f"Could not write {args.out}")
    print(args.out)
    return True


FACES = Path(__file__).resolve().parents[3] / "Tools" / "Python" / "models" / "face_detection_yunet_2023mar.onnx"
BRIGHT = 2 * 203  # nits: twice the picture's white, where skin starts to lose its drawing


def faces_in(place):
    """Every face of a picture: how light its skin is in nits, how much of it is past BRIGHT, how far its sides are apart."""
    meta, raw, size, _ = film.load(*place)
    rgb = film.frame(meta, raw, size, 0).astype(np.float32)[..., :3]
    height, width = rgb.shape[:2]
    small = cv2.resize(rgb, (width // 3, height // 3), interpolation=cv2.INTER_AREA)
    boxes = []
    for part in (
        50,
        85,
        97,
    ):  # a dark face in a bright picture and the other way round: found at one of these exposures
        shown = np.clip(small * 0.5 / max(float(np.percentile(small @ LUMINANCE, part)), 1e-4), 0, 1) ** (1 / 2.2)
        finder = cv2.FaceDetectorYN.create(str(FACES), "", (width // 3, height // 3), 0.75)
        _, rows = finder.detect((255 * shown[..., ::-1]).astype(np.uint8).copy())
        boxes += [tuple(3 * float(v) for v in row[:4]) for row in (rows if rows is not None else [])]
    found = []
    for x, y, w, h in boxes:
        if h < 150 or any(abs(x - o[0]) < w / 2 and abs(y - o[1]) < h / 2 for o, *_ in found):
            continue
        x0, x1 = int(max(x + 0.2 * w, 0.0)), int(min(x + 0.8 * w, width))
        y0, y1 = int(max(y + 0.2 * h, 0.0)), int(min(y + 0.85 * h, height))
        if x1 - x0 < 40 or y1 - y0 < 40:
            continue
        nits = luminance_nits(rgb[y0:y1, x0:x1])
        sides = np.sort([float(np.median(half)) for half in np.array_split(nits, 2, axis=1)])
        reach = int(0.85 * h)
        cx = min(max(int(x + w / 2), reach), max(width - reach, reach))
        cy = min(max(int(y + h / 2), reach), max(height - reach, reach))
        part = rgb[max(cy - reach, 0) : cy + reach, max(cx - reach, 0) : cx + reach]
        name = f"{place[0].name} {place[1]} {np.median(nits):.0f} nits, {100 * np.mean(nits > BRIGHT):.0f}% bright"
        shown = cv2.resize(part, (480, 480), interpolation=cv2.INTER_AREA)
        # What is left of the skin's drawing where it is brightest: its detail against its level, 1 = as elsewhere on it
        level = cv2.GaussianBlur(nits, (0, 0), 6)
        drawing = np.abs(nits - level) / np.maximum(level, 0.01)
        top = level > np.percentile(level, 80)
        kept = float(np.median(drawing[top]) / max(np.median(drawing[~top]), 1e-6))
        apart = sides[1] / max(sides[0], 0.01)
        most = float(np.percentile(nits, 95))
        words = (
            f"the brightest twentieth past {most:.0f}; one side {apart:.1f} times the other; drawing there {kept:.2f}"
        )
        found.append(((x, y), float(np.median(nits)), float(np.mean(nits > BRIGHT)), words, name, shown))
    return found


def faces(args):
    from concurrent.futures import ThreadPoolExecutor

    cv2.utils.logging.setLogLevel(cv2.utils.logging.LOG_LEVEL_ERROR)
    places = [(folder, path.stem) for folder in args.folders for path in sorted(folder.glob("r[0-9][0-9]_*.json"))]
    with ThreadPoolExecutor(4) as pool:
        found = [one for some in pool.map(faces_in, places) for one in some]
    if not found:
        raise ValueError("No faces in these folders")
    found.sort(key=lambda one: (-one[2], -one[1]))
    print(f"{len(found)} faces in {len(places)} pictures")
    for mode in sorted({one[4].split()[1].partition("_")[2] for one in found}):
        some = [one for one in found if one[4].split()[1].partition("_")[2] == mode]
        light = [one[1] for one in some]
        print(
            f"  {mode}: {len(some)} faces, median {np.median(light):.0f} nits, {min(light):.1f} to {max(light):.0f}; more than"
            f" a tenth of the skin past {BRIGHT} nits on {sum(one[2] > 0.1 for one in some)}"
        )
    for *_, words, name, _ in found[: args.worst]:
        print(f"  {name}; {words}")
    # Show every face at the same exposure, with a neutral patch at BRIGHT mapped to white.
    cells = [
        cell(one[5], (0, 0, 480, 480), 480, SCRGB_NITS / BRIGHT, one[4])
        for one in found[args.first : args.first + args.count]
    ]
    cells += [np.zeros_like(cells[0])] * (-len(cells) % 4)
    if not cv2.imwrite(str(args.out), np.vstack([np.hstack(cells[i : i + 4]) for i in range(0, len(cells), 4)])):
        raise OSError(f"Could not write {args.out}")
    print(args.out)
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
    one.add_argument("--frames", type=int, default=1)
    one.add_argument("--settle", type=int, default=40)
    one.add_argument("--wait", type=float, default=2.0)
    one.add_argument("--cuts", type=int, default=40)
    one.add_argument("--minutes", type=float, default=1.5, help="for each film of cuts, at most")
    one.add_argument("--quality", action="store_true")
    one.add_argument("--modes", default=",".join(MODES))
    one.add_argument("--also", nargs="*", action="extend", default=[], metavar="NAME:TOGGLES")
    one.add_argument("--ini", nargs="*", action="extend", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("opening")
    one.add_argument("--device-profile", type=Path, help="Use a backup ff7rebirthdevice.sav for this recording only")
    one.add_argument("--addon", type=Path, help="Temporarily use this build with replay backup and restoration")
    one.add_argument("folder", type=Path)
    one.add_argument("chapter", type=int)
    one.add_argument("mode", choices=("game", "default", "rt", "pt"))
    one.add_argument("--quality", action="store_true")
    one.add_argument("--cuts", type=int, default=6)
    one.add_argument("--frames", type=int, default=4)
    one.add_argument("--minutes", type=float, default=1.5)
    one.add_argument("--set", action="append", default=[], metavar="TOGGLE=VALUE")
    one.add_argument("--ini", action="append", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("inn")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--bevel", action="store_true")
    one.add_argument("--check-edge", action="store_true")
    one = commands.add_parser("specks")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--step", default="cuts")
    one.add_argument("--cut", type=int, required=True)
    one.add_argument("--box", default="")
    one.add_argument("--squares", type=int, default=0)
    one.add_argument("--distinct", action="store_true")
    one.add_argument("--patches", action="store_true")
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
    one = commands.add_parser("grain")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--out", type=Path, required=True)
    one.add_argument("--worst", type=int, default=6)
    one = commands.add_parser("dots")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--out", type=Path, required=True)
    one.add_argument("--worst", type=int, default=6)
    one.add_argument("--game", action="store_true")
    one = commands.add_parser("faces")
    one.add_argument("folders", type=Path, nargs="+")
    one.add_argument("--out", type=Path, required=True)
    one.add_argument("--worst", type=int, default=10)
    one.add_argument("--first", type=int, default=0)
    one.add_argument("--count", type=int, default=16)
    args = parser.parse_args()
    does = {
        "record": record,
        "opening": opening,
        "inn": inn,
        "specks": specks,
        "grain": grain,
        "dots": dots,
        "faces": faces,
        "sheet": sheet,
        "cuts": cuts,
    }
    return 0 if does[args.command](args) else 1


if __name__ == "__main__":
    sys.exit(main())
