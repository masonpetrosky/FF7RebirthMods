"""Every shot of the Chapter 12 cabin from its camera cut on, at full size (shared analysis Python).

tools/cut_film.py record FOLDER game|default|rt|pt [--quality] [--addon FILE] [--frames 32] [--shots 14-26] [--box X0,Y0,X1,Y1]
                         [--set TOGGLE=VALUE ...] [--ini KEY=VALUE ...]
tools/cut_film.py sheet OUT.png FOLDER[,FOLDER...] SHOT FRAME[,FRAME...] [--box X0,Y0,X1,Y1] [--gain 1] [--ms]
tools/cut_film.py noise GAME[,FOLDER...] [--shots 15,17,...] [--skin 1.25]
tools/cut_film.py hair FOLDER[,FOLDER...]
tools/cut_film.py list FOLDER

record  one flight of the Chapter 12 opening in that lighting (cabin_sweep.lighting_settings), the first --frames
        presents of each shot kept (the capturer's cuts=N). --box defaults to the part of the 4K picture that holds
        the faces of every cabin shot (FACES), 11 MB a frame, 4.6 GB a flight: whole 4K frames, 33 MB each, outran
        this drive's writes in the first shot. Delete a film once it is judged. --set gives capture toggles for the
        whole film (pt_debug=16, ao=0; the list is in RayTracing/docs/settings.md), --ini settings of the ray
        tracing's for the session, or another part's as SECTION/KEY=VALUE: NpcMotion/RayReconstructionGuide=7 films
        the colour Ray Reconstruction gets instead of what it makes of it.
sheet   frames since the cut (0 the cut's own) across, films down, in colour. --box in the picture's own pixels.
        --ms takes the frames nearest those milliseconds after the cut instead: poses match by time, Ray
        Reconstruction's history by frames.
noise   on the skin of each shot's faces (SKIN), how much the picture changes from one frame to the next after the
        cut, and how far its patches are from the first film's, the game's own, at the same moments: RayTracing/tools/
        cut_noise.py's grain and blotch, in PQ x 1000 (10 a just visible step). What a bruise is made of. The game's
        row is what its own motion gives. No patches (a dash) where the first film has no frame within SAME_POSE ms:
        it runs faster, so its --frames end sooner.
hair    native 4K patch contrast after camera cuts, in PQ thousandths. Includes real strand detail.
        Compare the early burst to later frames and to skin and upholstery in the same run.
        Use the crop 1160,190,3360,1140 or a wider one. Each film needs a separate flight.
list    the shots a film holds, their frames and clock.

Shots are numbered as cabin_sweep.py numbers them (14 the first seat, 24 the close-up).
"""

import argparse
import shutil
import sys
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cabin_sweep
import check_cabin as cabin
import check_place
import film
import frame_capture
import game

STEP = "cuts"
# Where each shot's faces and arms are while it is new, in the 4K picture's pixels.
SKIN = {
    15: (1560, 440, 2160, 1240),
    16: (1900, 500, 3100, 1600),
    17: (1560, 290, 2260, 1300),
    19: (1560, 440, 1860, 840),
    21: (1760, 390, 2460, 1140),
    24: (1560, 290, 2400, 1290),
    25: (1560, 440, 2360, 1440),
}
PAIRS = (0, 1, 2, 3, 5, 8, 12, 20, 28)  # the frames since the cut that `noise` holds against the next
SAME_POSE = 10.0  # ms two films' frames may be apart for their patches to be compared
FACES = "1560,290,3640,1610"
FIRST = min(cabin.BOXES)


def check_capacity(folder: Path, box: str, total: int, scale: int = 1):
    """Budget for the 4K RGB10 swap chain and the recorder's 16 GiB reserve."""
    x, y, right, bottom = (0, 0, 3840, 2160) if box == "whole" else map(int, box.split(","))
    if total <= 0 or not (0 <= x < right <= 3840 and 0 <= y < bottom <= 2160):
        raise ValueError("Expected positive frame count and a crop inside 3840x2160")
    if scale < 1:
        raise ValueError("Expected a positive capture scale")
    needed = max(1, (right - x) // scale) * max(1, (bottom - y) // scale) * total * 4
    volume = folder.resolve()
    if not volume.exists():
        volume = next((path for path in volume.parents if path.exists()), volume)
    free = shutil.disk_usage(volume).free
    if free < needed + (16 << 30):
        raise ValueError(
            f"Film needs {needed / 2**30:.2f} GiB plus 16 GiB reserve, {free / 2**30:.2f} GiB free. "
            "Reduce --frames or --box."
        )


def record(args):
    first, _, last = args.shots.partition("-")
    first, last = int(first), int(last or first)
    if first < FIRST or last < first:
        raise ValueError(f"Shots run from {FIRST} on")
    settings = cabin_sweep.lighting_settings(args.mode, args.quality)
    own = [f"cuts={args.frames}", *args.set]
    if args.box != "whole":
        own += [f"{k}={v}" for k, v in zip(("x0", "y0", "x1", "y1"), args.box.split(","), strict=True)]
    total = args.frames * (last - first + 1)
    if not 1 <= args.frames <= 1000 or total > 100000:
        raise ValueError("Expected 1-1000 presents per cut and at most 100000 in total")
    toggles = dict(pair.split("=", 1) for pair in args.set)
    check_capacity(args.folder, args.box, total, int(toggles.get("scale", "1")))
    settings.update(
        CaptureKey="220",
        DumpFolder=str(args.folder.resolve()),
        CaptureSequence=f"{STEP}:{total}:1:{','.join(own)}",
        **dict(pair.split("=", 1) for pair in args.ini),
    )
    print(settings["CaptureSequence"], flush=True)

    def run(started):
        initial = game.log_since(started)

        def before_first(text):
            match = cabin.find_shot(text, cabin.FIRST_SHOT[:-1])  # the shot before FIRST
            return check_place.CRASH in text or (match and text.count(cabin.CUT) >= match[0] + first - FIRST)

        if not game.wait_for(started, before_first, 60 + 12 * (first - FIRST + 8), f"the shot before {first}"):
            return False
        if check_place.CRASH in game.log_since(started) or not game.tap(220, False, 0):
            return False
        done = f"Frame capture step written: {STEP} ("
        if not game.wait_for(
            started,
            lambda s: any(key in s for key in (done, "Frame capture cancelled", check_place.CRASH)),
            30 + 6 * (last - first + 1),
            "the film",
        ):
            return False
        log = game.log_since(started)
        if done not in log:
            for line in log.splitlines():
                if "Frame capture cancelled" in line:
                    print(line)
        return done in log and (args.mode == "game" or check_place.healthy(log, len(initial)))

    save = cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not check_place.replay(args.folder, save, run, settings, addon=args.addon):
        return False
    listing(args.folder)
    return True


def shots(folder):
    """The film's frames by shot: ({shot: [frame indices]}, film.load's four)."""
    log = (Path(folder) / "ReShade.log").read_text(encoding="utf-8")
    match = cabin.find_shot(log, cabin.FIRST_SHOT)
    if not match:
        raise ValueError(f"The shots leading to the first seat are not in {folder}'s log")
    before = log.count(cabin.CUT, 0, log.index("Frame capture started"))
    loaded = film.load(folder, STEP)
    held = {}
    for i, count in enumerate(film.cuts_of(folder, STEP)):
        held.setdefault(before + count - match[0] + FIRST, []).append(i)
    return held, loaded


def since_cut(loaded, frames):
    meta, _, _, times = loaded
    return [1000.0 * (times[i][0] - times[frames[0]][0]) / meta["qpc_frequency"] for i in frames]


def listing(folder):
    held, loaded = shots(folder)
    meta = loaded[0]
    print(f"{folder}: {meta['width']}x{meta['height']} of {meta['crop']}, {meta['count']} frames")
    for shot, frames in held.items():
        ms = since_cut(loaded, frames)
        print(f"  shot {shot}: {len(frames)} frames from {loaded[3][frames[0]][1]}, {ms[-1]:.0f} ms")


def sheet(args):
    from PIL import Image, ImageDraw, ImageFont

    font = ImageFont.truetype("C:/Windows/Fonts/segoeuib.ttf", 20)
    wanted = [float(v) for v in args.at.split(",")]
    rows = []
    for folder in args.folders.split(","):
        held, loaded = shots(folder)
        meta, raw, size, _ = loaded
        frames = held[args.shot]
        ms = np.array(since_cut(loaded, frames))
        cells = []
        for value in wanted:
            k = int(np.argmin(abs(ms - value))) if args.ms else int(value)
            if not 0 <= k < len(frames):
                raise ValueError(f"Shot {args.shot} of {folder} has {len(frames)} frames")
            rgb = film.frame(meta, raw, size, frames[k])
            if args.box:
                x0, y0, x1, y1 = (int(v) for v in args.box.split(","))
                cx, cy = meta["crop"][:2]
                rgb = rgb[y0 - cy : y1 - cy, x0 - cx : x1 - cx]
            cell = Image.fromarray(frame_capture.to_sdr(np.ascontiguousarray(rgb) * args.gain))
            label = f"{Path(folder).name}  frame {k}  +{ms[k]:.0f} ms"
            ImageDraw.Draw(cell).text((8, 4), label, font=font, fill="white", stroke_width=2, stroke_fill="black")
            cells.append(np.asarray(cell))
        rows.append(np.concatenate(cells, axis=1))
    image = Image.fromarray(np.concatenate(rows, axis=0))
    image.save(args.out)
    print(args.out, image.size)


def shot_noise(job):
    """One shot in every film: {film: (grain steps, blotch steps, patches against the first film)}, skin pixels."""
    import cut_noise
    import cv2

    folders, shot, skin = job
    cv2.setNumThreads(1)
    x0, y0, x1, y1 = SKIN[shot]
    rows, theirs, pixels = {}, None, 0
    for folder in folders:
        held, loaded = shots(folder)
        meta, raw, size, _ = loaded
        frames = held.get(shot, [])
        if len(frames) < PAIRS[-1] + 2:
            continue
        cx, cy = meta["crop"][:2]
        ms = np.array(since_cut(loaded, frames))

        def at(k, held_frames=frames, info=(meta, raw, size, cx, cy)):
            info_meta, info_raw, info_size, left, top = info
            whole = film.frame(info_meta, info_raw, info_size, held_frames[k])
            return np.ascontiguousarray(whole[y0 - top : y1 - top, x0 - left : x1 - left]).astype(np.float32)

        grain, blotch, apart = [], [], []
        for k in PAIRS:
            now, after = at(k), at(k + 1)
            light = cut_noise.linear_luminance(now)
            pq = [
                frame_capture.pq_encode(cut_noise.linear_luminance(f) * 80.0).astype(np.float32) for f in (now, after)
            ]
            fine = pq[0] - cv2.blur(pq[0], (5, 5))
            smooth = np.sqrt(cv2.blur(fine * fine, (15, 15))) < 0.008  # (hair, cloth and edges have fine detail nearby)
            red = now[..., 0] > skin * cv2.blur(now[..., 1], (5, 5))
            mask = cv2.morphologyEx((red & smooth & (light > 0.004)).astype(np.uint8), cv2.MORPH_OPEN, np.ones((9, 9)))
            mask = cv2.erode(mask, np.ones((9, 9), np.uint8)) > 0
            weight = mask.astype(np.float32)
            if mask.sum() < 400:
                grain.append(np.nan), blotch.append(np.nan), apart.append(np.nan)
                continue
            fine_now, patch_now = cut_noise.bands(pq[0], weight)
            fine_after, patch_after = cut_noise.bands(pq[1], weight)
            grain.append(1000 * cut_noise.trimmed_rms((fine_after - fine_now)[mask]))
            blotch.append(1000 * cut_noise.trimmed_rms((patch_after - patch_now)[mask]))
            pixels = max(pixels, int(mask.sum()))
            if theirs is None:
                apart.append(0.0)
                continue
            their_at, their_ms = theirs
            nearest = int(np.argmin(abs(their_ms - ms[k])))
            if abs(their_ms[nearest] - ms[k]) > SAME_POSE:
                apart.append(np.nan)
                continue
            other = their_at(nearest)
            other_pq = frame_capture.pq_encode(cut_noise.linear_luminance(other) * 80.0).astype(np.float32)
            apart.append(1000 * cut_noise.trimmed_rms((cut_noise.bands(other_pq, weight)[1] - patch_now)[mask]))
        rows[folder] = (grain, blotch, apart)
        if theirs is None:
            theirs = (at, ms)
    return shot, pixels, rows


def table_row(name, parts):
    def cell(v):
        return "    -" if np.isnan(v) else f"{v:5.1f}"

    return f"  {name:14s} " + " | ".join(" ".join(cell(v) for v in part) for part in parts)


def shot_list(text):
    """14-17,20 as [14, 15, 16, 17, 20]."""
    out = []
    for part in text.split(","):
        first, _, last = part.partition("-")
        out += range(int(first), int(last or first) + 1)
    return out


def noise(args):
    import warnings
    from concurrent.futures import ProcessPoolExecutor

    folders = args.folders.split(",")
    wanted = shot_list(args.shots) if args.shots else sorted(SKIN)
    held = shots(folders[0])[0]
    if boxless := [shot for shot in wanted if shot not in SKIN]:
        print(f"no box of skin for the shots {boxless} (SKIN)")
    jobs = [(folders, shot, args.skin) for shot in wanted if shot in held and shot in SKIN]
    head = " ".join(f"{k:5d}" for k in PAIRS)
    print(f"{'':16s} {head}  grain | {head}  blotch | {head}  patches against {Path(folders[0]).name}'s")
    every = {folder: [] for folder in folders}
    with ProcessPoolExecutor(max_workers=4) as pool:
        for shot, pixels, rows in pool.map(shot_noise, jobs):
            print(f"shot {shot}, {pixels} pixels of skin")
            for folder, parts in rows.items():
                every[folder].append(parts)
                print(table_row(Path(folder).name, parts))
    print("the shots' medians")
    for folder, parts in every.items():
        if parts:
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", RuntimeWarning)  # (no shot measured there)
                middle = np.nanmedian(np.array(parts), axis=0)
            print(table_row(Path(folder).name, middle))


# Shot, label, rectangle in the original 3840 x 2160 image. Valid near the cut only.
HAIR_PATCHES = (
    (14, "rear hair", (2390, 735, 2472, 885)),
    (14, "seat", (2070, 665, 2265, 805)),
    (15, "Cid", (1272, 210, 1434, 315)),
    (17, "Cloud", (1400, 630, 1514, 828)),
    (17, "skin", (1760, 803, 1911, 938)),
    (25, "Aerith left", (1555, 684, 1665, 914)),
    (25, "Aerith right", (2580, 424, 2730, 621)),
    (25, "skin", (1957, 809, 2107, 962)),
    (26, "Aerith wide", (3237, 592, 3315, 749)),
)


def hair(args):
    import cut_noise
    import cv2

    print("Shot and region       median fine contrast in PQ x 1000, 0-95 / 95-190 / 190-320 ms (samples)")
    for folder in args.folders.split(","):
        held, loaded = shots(folder)
        meta, raw, size, _ = loaded
        if meta["scale"] != 1:
            raise ValueError("Hair patches require full-resolution captures")
        left, top = meta["crop"][:2]
        print(folder)
        for shot, label, (x, y, right, bottom) in HAIR_PATCHES:
            if shot not in held:
                continue
            box = x - left, y - top, right - left, bottom - top
            samples: list[list[float]] = [[], [], []]
            for i, ms in zip(held[shot], since_cut(loaded, held[shot]), strict=True):
                if ms >= 320:
                    break
                rgb = film.frame(meta, raw, size, i, box)
                pq = frame_capture.pq_encode(cut_noise.linear_luminance(rgb) * 80.0).astype(np.float32)
                fine = pq - cv2.blur(pq, (5, 5))
                samples[int(ms >= 95) + int(ms >= 190)].append(1000 * cut_noise.trimmed_rms(fine))
            values = [f"{np.median(group):5.2f} ({len(group):2d})" if group else "    -     " for group in samples]
            print(f"{shot} {label:16s} " + "  ".join(values))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("folder", type=Path)
    one.add_argument("mode", choices=("game", "default", "rt", "pt"))
    one.add_argument("--quality", action="store_true")
    one.add_argument("--addon", type=Path, help="temporarily use this build and restore the installed one after replay")
    one.add_argument("--frames", type=int, default=32)
    one.add_argument("--shots", default="14-26")
    one.add_argument("--box", default=FACES, help="or whole")
    one.add_argument("--set", action="extend", nargs="+", default=[], metavar="TOGGLE=VALUE")
    one.add_argument("--ini", action="extend", nargs="+", default=[], metavar="KEY=VALUE")
    two = commands.add_parser("sheet")
    two.add_argument("out")
    two.add_argument("folders")
    two.add_argument("shot", type=int)
    two.add_argument("at")
    two.add_argument("--box", default="")
    two.add_argument("--gain", type=float, default=1.0)
    two.add_argument("--ms", action="store_true")
    four = commands.add_parser("noise")
    four.add_argument("folders")
    four.add_argument("--shots", default="")
    four.add_argument("--skin", type=float, default=1.25, help="skin's least red over green in this light")
    commands.add_parser("hair").add_argument("folders")
    three = commands.add_parser("list")
    three.add_argument("folder", type=Path)
    args = parser.parse_args()
    if args.command == "record":
        return 0 if record(args) else 1
    if args.command == "sheet":
        sheet(args)
    elif args.command == "hair":
        hair(args)
    elif args.command == "noise":
        noise(args)
    else:
        listing(args.folder)
    return 0


if __name__ == "__main__":
    sys.exit(main())
