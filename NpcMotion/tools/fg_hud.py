"""What Frame Generation does to the HUD: every shown picture kept, the generated ones told from the game's own (shared
analysis Python).

    fg_hud.py record OUT
    fg_hud.py analyse OUT [OUT ...] [--box X0,Y0,X1,Y1]
    fg_hud.py picture FILE.png X0,Y0,X1,Y1 [--times N] OUT[:PICTURE] [OUT[:PICTURE] ...]

record  asks tools/shown_frames.cpp's add-on, loaded in the running game, for its next 80 pictures: Frame Generation at
        2x, the camera turning behind a HUD that stands still, our Frame Limit low (Limit=48: 24 of the game's frames a
        second and 24 generated ones) so that the scene moves far between two. OUT gets frames.bin (33 MB a 4K picture:
        delete it afterwards) and frames.csv.
analyse tells the two kinds apart by the clock: a generated picture and the game's own are presented together, the
        generated one first. The HUD is what stays the same through all the game's own pictures while the scene moves:
        over those pixels (of the box), how far each kind is from it, and the worst picture of each.
picture puts the same part of several pictures one above the other, as SDR colour (PICTURE: a number, or "game" or
        "generated" for the worst of that kind).
Each preset (DlssFgPresetB=0 or 1) needs a session of its own: the game sends its Frame Generation options once. What came
of it on 2026-12-27: docs/dlss-models.md.
"""

import argparse
import re
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
SHOWN = ROOT / "build/shown"
STILL = 2.0  # levels of 255 a HUD pixel may differ through the game's own pictures (the scene's light shows through)
CLOSE = 0.002  # seconds between the two of a pair
OFF = 8.0  # levels from the game's own HUD that count as wrong
HDR10 = 24  # DXGI_FORMAT_R10G10B10A2_UNORM


def record(args):
    args.out.mkdir(parents=True)
    for name in ("go", "frames.bin", "frames.csv"):
        (SHOWN / name).unlink(missing_ok=True)
    (SHOWN / "go").touch()
    until = time.monotonic() + 40
    while not (SHOWN / "frames.bin").exists():
        if time.monotonic() > until:
            (SHOWN / "go").unlink(missing_ok=True)
            sys.exit("no pictures came: is the add-on loaded, and the game presenting?")
        time.sleep(0.1)
    for name in ("frames.bin", "frames.csv"):
        (SHOWN / name).rename(args.out / name)
    _, times = opened(args.out)
    print(f"{len(times)} pictures; ms between: {np.round(np.diff(times)[:9] * 1000, 1).tolist()}")


def opened(folder):
    """The pictures (packed 10-bit colours, not yet read) and their presents in seconds."""
    lines = (folder / "frames.csv").read_text().splitlines()
    head = re.match(r"# (\d+) x (\d+), pitch (\d+), format (\d+), counter (\d+)", lines[0])
    if not head or int(head[4]) != HDR10:
        sys.exit(f"{folder}: not HDR10 pictures: {lines[0]}")
    width, height, pitch, _, frequency = map(int, head.groups())
    times = np.array([int(line.split(",")[1]) for line in lines[2:]]) / frequency
    pictures = np.memmap(folder / "frames.bin", np.uint32, "r").reshape(len(times), height, pitch // 4)
    return pictures[:, :, :width], times


def colours(packed):
    return np.stack([packed & 1023, packed >> 10 & 1023, packed >> 20 & 1023], -1).astype(np.float32) / 1023


def light(packed):
    """The picture's brightness in levels of 255 (as coded: near even steps for the eye)."""
    return colours(packed) @ np.array([0.2627, 0.678, 0.0593], np.float32) * 255


def generated(times):
    """Which pictures are generated: the first of two presented together. One alone is the game's own (Frame Generation
    leaves out what it cannot make, as in a very fast turn), and the first few, bunched by the start, are neither."""
    close = np.diff(times) < CLOSE
    made = np.append(close, False)
    made[:4] = False
    if (made[1:] & made[:-1]).any():
        sys.exit("more than two pictures presented together: is it 2x?")
    return made


def measured(folder, box):
    """How far the pictures of each kind are from the HUD: what stays the same, to a level or two, through all the
    game's own pictures while the scene moves behind it."""
    pictures, times = opened(folder)
    x0, y0, x1, y1 = box
    made = generated(times)
    own = ~made
    own[:4] = False
    level = np.stack([light(p[y0:y1, x0:x1]) for p in pictures])
    low, right, high = np.percentile(level[own], (5, 50, 95), axis=0)
    hud = high - low <= STILL
    worst = {}
    print(f"{folder}: {made.sum()} generated, {own.sum()} of the game's own; {hud.sum()} HUD pixels")
    if not hud.any():
        sys.exit("nothing stays the same there")
    for name, kind in (("game", own), ("generated", made)):
        which = np.flatnonzero(kind)
        far = np.abs(level[which][:, hud] - right[hud])
        wrong = (far > OFF).mean(axis=1)
        worst[name] = int(which[wrong.argmax()])
        print(
            f"  {name:9} HUD off by {far.mean():.3f} levels, {100 * wrong.mean():.3f}% of it by over {OFF:.0f}, "
            f"worst picture {100 * wrong.max():.3f}% (#{worst[name]})"
        )
    return worst


def shown(packed):
    """HDR10 as SDR colour: white 203 nits, extended Reinhard to 1000 nits (tools/noise_session.py's to_sdr)."""
    m1, m2, c1, c2, c3 = 0.1593017578125, 78.84375, 0.8359375, 18.8515625, 18.6875
    e = colours(packed) ** (1 / m2)
    nits = 10000 * (np.maximum(e - c1, 0) / (c2 - c3 * e)) ** (1 / m1)
    to_709 = np.array([[1.6605, -0.5876, -0.0728], [-0.1246, 1.1329, -0.0083], [-0.0182, -0.1006, 1.1187]], np.float32)
    x = np.maximum(nits @ to_709.T, 0) / 203
    white = 1000 / 203
    m = np.clip(x * (1 + x / (white * white)) / (1 + x), 0, 1)
    return (np.where(m <= 0.0031308, 12.92 * m, 1.055 * m ** (1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)


def picture(args):
    x0, y0, x1, y1 = box = box_of(args.box)
    parts = []
    for given in args.of:
        folder, _, which = given.partition(":")
        which = which or "generated"
        number = int(which) if which.isdigit() else measured(Path(folder), box)[which]
        parts.append(shown(opened(Path(folder))[0][number, y0:y1, x0:x1]))
        parts.append(np.full((6, x1 - x0, 3), 255, np.uint8))
    image = Image.fromarray(np.concatenate(parts[:-1]))
    image.resize((image.width * args.times, image.height * args.times), Image.Resampling.NEAREST).save(args.file)


def box_of(text):
    return [int(v) for v in text.split(",")]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("out", type=Path)
    one = commands.add_parser("analyse")
    one.add_argument("out", type=Path, nargs="+")
    one.add_argument("--box", default="0,0,3840,2160")
    one = commands.add_parser("picture")
    one.add_argument("file", type=Path)
    one.add_argument("box")
    one.add_argument("of", nargs="+")
    one.add_argument("--times", type=int, default=1)
    args = parser.parse_args()
    if args.command == "record":
        record(args)
    elif args.command == "picture":
        picture(args)
    else:
        for folder in args.out:
            measured(folder, box_of(args.box))


if __name__ == "__main__":
    main()
