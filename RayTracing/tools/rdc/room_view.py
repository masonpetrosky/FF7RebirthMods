"""A saved scene from cameras of choice, under our light and under the game's bake, without starting the game.

    room_view.py FOLDER SCENE OUT.png --camera X,Y,Z,YAW,PITCH,ACROSS[,WIDTH,HEIGHT[,FRAMES]] [...] [--arm NAME]
                 [--white NITS] [--still PNG --base ARM] [--target PNG] [--lamps FILE] [--lamp-lift RULE] [--day-raise RULE] [--glow]
                 [--glow-lift RULE] [--fill SHARE] [--again] [--at NAME=X,Y ...]

FOLDER holds the captures (replay_capture_set.py's), ACROSS is the picture's width in degrees. probes_test's --view
(tests/room_view.hlsl) sums what lights each pixel's surface part by part; from those OUT.png shows a row a camera: the
scene as the game lights it (its sun and lamps, and the bake for the rest, less what its screen-space occlusion takes
off that: game_occlusion) and as we do, at the given white. With
--still, a picture of the game's from the first camera, a row before them: that picture, and with its light swapped for
ours. The parts of another arm (--base) stand for the game's light there, so that an arm with other lamps is judged
against the game's own. Reflections and the glow of a surface itself are not in it. Props and people stand as captured.
--at: the light at those points of the first camera's picture (in 1672 x 941), ours over the game's; with --still what
the picture has there in percent of white and would have by our light, and with --target what that picture has.
Run with Documents\\Tools\\Python\\analysis (numpy, Pillow), the game closed.
"""

import argparse
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
from pfm_png import read_pfm  # noqa: E402
from replay_capture_set import scene_test  # noqa: E402

LUMINANCE = np.array([0.2126, 0.7152, 0.0722])
PARTS = ("colour", "sun", "lamps", "rest", "day", "bake", "where", "glow", "room", "self")
GRID = (1672, 941)  # the points' picture


def trace(args, arm, lamps, again):
    """Each camera's parts of the scene's light."""
    log = ROOT / "build" / "room_view" / f"{args.scene}-{arm}"
    key, cmd = scene_test(args.captures.resolve(), log, args.scene, "player", "player", "--player-view", *args.camera)
    pictures = log / key
    names = [{part: pictures / f"player_view{i}_{part}.pfm" for part in PARTS} for i in range(len(args.camera))]
    if not again or not names[-1][PARTS[-1]].exists():
        if lamps:
            cmd += ["--more-lamps", lamps.resolve()]
        if args.lamp_lift:
            cmd += ["--lamp-lift", args.lamp_lift]
        if args.day_raise:
            cmd += ["--day-raise", args.day_raise]
        if args.glow:
            cmd.append("--glow")
        if args.glow_lift:
            cmd += ["--glow-lift", args.glow_lift]
        if args.fill is not None:
            cmd += ["--fill", str(args.fill)]
        done = subprocess.run([str(c) for c in cmd if c != "--gbv"], cwd=ROOT, capture_output=True, text=True)
        if done.returncode != 0:
            raise SystemExit(f"{done.stdout}{done.stderr}\n{(pictures / 'player.txt').read_text()[-3000:]}")
    return [{part: read_pfm(path) for part, path in view.items()} for view in names]


def game_occlusion(parts):
    """What the game's screen-space occlusion leaves of its bake at each pixel, by how open our rays find the place (the
    mean of their length over a metre): a fit to AmbientOcclusionTexture in the saved frames of Kalm's inn and the
    ship's hall (2026-12-28; 0.85 and 0.86 in the mean, a pixel within 0.1). On skin the game takes it twice, on hair
    less: judge people by ambient_look.py, which runs the game's own composite."""
    return 0.88 * np.clip(parts["room"][..., 2:], 0.05, 1) ** 0.4


def lights(parts):
    """What lights each pixel (nits a white surface would have): the game's way, ours, and ours with the day as it comes."""
    direct = parts["sun"] + parts["lamps"]
    bake = np.repeat(parts["bake"][..., :1], 3, -1)
    unraised = direct + parts["glow"] + parts["rest"] + parts["day"]
    ours = unraised + parts["day"] * (parts["bake"][..., 2:] - 1) + parts["room"][..., :1] * bake
    return direct + bake * game_occlusion(parts), ours, unraised


def to_linear(srgb):
    return np.where(srgb <= 0.04045, srgb / 12.92, ((srgb + 0.055) / 1.055) ** 2.4)


def to_png(linear):
    x = np.clip(linear, 0, 1)
    return (np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(x, 1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)


def picture(path, size):
    image = Image.open(path).convert("RGB").resize(size, Image.Resampling.LANCZOS)
    return to_linear(np.asarray(image, np.float64) / 255)


def shown(share):
    """A plain curve for the eye: straight below two fifths of white, bent to it above."""
    x = np.maximum(share, 0)
    return np.where(x < 0.4, x, 1 - 0.6 * np.exp(-np.maximum(x - 0.4, 0) / 0.6))


def percent(picture, box):
    return 100 * (picture[box] @ LUMINANCE).mean()


def tell(points, parts, swap, still, target):
    height, width = swap.shape
    nits = {name: parts[name] @ LUMINANCE for name in ("colour", "sun", "lamps", "glow", "rest", "day")}
    for point in points:
        name, at = point.split("=")
        x, y = (float(v) for v in at.split(","))
        px, py = int(x * width / GRID[0]), int(y * height / GRID[1])
        box = np.s_[max(py - 2, 0) : py + 3, max(px - 2, 0) : px + 3]
        bake = parts["bake"][box].mean((0, 1))
        where = parts["where"][py, px]
        room = parts["room"][box].mean((0, 1))
        seen = (
            f"{percent(still, box):5.1f}% -> {percent(still, box) * swap[box].mean():5.1f}%"
            if still is not None
            else ""
        )
        wanted = f" ({percent(target, box):5.1f}%)" if target is not None else ""
        print(
            f"{name:>14} {seen}{wanted}  x{swap[box].mean():5.2f}  bake {bake[0]:7.2f}  sun {nits['sun'][box].mean():7.2f}  "
            f"lamps {nits['lamps'][box].mean():7.2f}  glow {nits['glow'][box].mean():6.2f}  "
            f"rest {nits['rest'][box].mean():6.2f}  "
            f"day {nits['day'][box].mean():6.2f} x{bake[2]:4.2f} (brings {bake[1]:6.2f})  "
            f"lacks {room[1]:.2f}, open {room[2]:.2f}: {room[0]:.2f} of the bake  "
            f"colour {nits['colour'][box].mean():.3f}  at {where[0]:.0f} {where[1]:.0f} {where[2]:.0f}"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("captures", type=Path)
    parser.add_argument("scene")
    parser.add_argument("out", type=Path)
    parser.add_argument("--camera", nargs="+", required=True)
    parser.add_argument("--arm", default="now")
    parser.add_argument("--base")
    parser.add_argument("--white", type=float, default=128, help="nits (1 over the frame's pre-exposure)")
    parser.add_argument("--still", type=Path)
    parser.add_argument("--target", type=Path)
    parser.add_argument("--lamps", type=Path, help="point lights beside the frame's (probes_test.cpp, --more-lamps)")
    parser.add_argument(
        "--lamp-lift", help="how the lamps are lifted (replay_scene.py); without it by the build's rule"
    )
    parser.add_argument("--day-raise", help="and how the day is raised where it is shown (replay_scene.py)")
    parser.add_argument("--glow", action="store_true", help="with the props that glow as lights (replay_scene.py)")
    parser.add_argument("--glow-lift", help="and how those are lifted (replay_scene.py)")
    parser.add_argument("--fill", type=float, help="the least light of a room, of the bake's (else the build's share)")
    parser.add_argument("--again", action="store_true", help="keep the arm's pictures that stand already")
    parser.add_argument("--at", nargs="*", default=[])
    args = parser.parse_args()
    views = trace(args, args.arm, args.lamps, args.again)
    bases = trace(args, args.base, None, True) if args.base else views
    rows = []
    for i, (parts, base) in enumerate(zip(views, bases, strict=True)):
        _, ours, raw = lights(parts)
        game = lights(base)[0]
        # (On the surface's own colour: orange light shows more on brown wood than on grey stone.)
        swap = (parts["colour"] * ours @ LUMINANCE + 1e-5) / (parts["colour"] * game @ LUMINANCE + 1e-5)
        still = picture(args.still, swap.shape[::-1]) if args.still and i == 0 else None
        target = picture(args.target, swap.shape[::-1]) if args.target and i == 0 else None
        if still is not None:
            # Each colour by its own light. (The bake is saved grey, and in the inn it is: within 4% in each colour by the
            # saved frame's composite, 2026-12-28.)
            rows.append([still, shown(still * (ours + 1e-4) / (game + 1e-4))])
        rows.append([shown(parts["colour"] * light / args.white) for light in (game, ours)])
        mean = [(np.minimum(parts["colour"] * x / args.white, 1) @ LUMINANCE).mean() for x in (game, ours, raw)]
        print(
            f"{args.arm}, camera {i}: the picture's mean over the game's {mean[1] / mean[0]:.2f} "
            f"(the day not raised {mean[2] / mean[0]:.2f})"
        )
        if i == 0:
            tell(args.at, parts, swap, still, target)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(to_png(np.concatenate([np.concatenate(row, 1) for row in rows], 0))).save(args.out)


if __name__ == "__main__":
    main()
