"""A saved scene from cameras of choice under our light, without starting the game.

    room_view.py FOLDER SCENE OUT.png --camera X,Y,Z,YAW,PITCH,ACROSS[,WIDTH,HEIGHT[,FRAMES]] [...] [--arm NAME]
                 [--white NITS] [--lamps FILE] [--lamp-lift RULE] [--eye TIMES] [--again] [--at NAME=X,Y ...]

FOLDER holds the captures (replay_capture_set.py's), ACROSS is the picture's width in degrees. probes_test's --view
(tests/room_view.hlsl) sums what lights each pixel's surface part by part; from those OUT.png shows a row a camera, at
the given white: the scene with the day as it is there, and as the eye sees it that has adjusted to the place. Reflections
and the glow of a surface itself are not in it. Props and people stand as captured. --at: the light at those points of the
first camera's picture (in 1672 x 941).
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
PARTS = ("colour", "sun", "lamps", "rest", "day", "eye", "where")
GRID = (1672, 941)  # the points' picture


def trace(args):
    """Each camera's parts of the scene's light."""
    log = ROOT / "build" / "room_view" / f"{args.scene}-{args.arm}"
    key, cmd = scene_test(args.captures.resolve(), log, args.scene, "player", "player", "--player-view", *args.camera)
    pictures = log / key
    names = [{part: pictures / f"player_view{i}_{part}.pfm" for part in PARTS} for i in range(len(args.camera))]
    if not args.again or not names[-1][PARTS[-1]].exists():
        if args.lamps:
            cmd += ["--more-lamps", args.lamps.resolve()]
        if args.lamp_lift:
            cmd += ["--lamp-lift", args.lamp_lift]
        if args.eye:
            cmd += ["--eye", str(args.eye)]
        done = subprocess.run([str(c) for c in cmd if c != "--gbv"], cwd=ROOT, capture_output=True, text=True)
        if done.returncode != 0:
            raise SystemExit(f"{done.stdout}{done.stderr}\n{(pictures / 'player.txt').read_text()[-3000:]}")
    return [{part: read_pfm(path) for part, path in view.items()} for view in names]


def to_png(linear):
    x = np.clip(linear, 0, 1)
    return (np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(x, 1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)


def shown(share):
    """A plain curve for the eye: straight below two fifths of white, bent to it above."""
    x = np.maximum(share, 0)
    return np.where(x < 0.4, x, 1 - 0.6 * np.exp(-np.maximum(x - 0.4, 0) / 0.6))


def tell(points, parts):
    height, width = parts["colour"].shape[:2]
    for point in points:
        name, at = point.split("=")
        x, y = (float(v) for v in at.split(","))
        px, py = int(x * width / GRID[0]), int(y * height / GRID[1])
        box = np.s_[max(py - 2, 0) : py + 3, max(px - 2, 0) : px + 3]
        nits = "  ".join(
            f"{part} {(parts[part] @ LUMINANCE)[box].mean():7.2f}" for part in ("sun", "lamps", "rest", "day")
        )
        where = parts["where"][py, px]
        print(
            f"{name:>14}  {nits} x{parts['eye'][box][..., 0].mean():4.2f}  "
            f"colour {(parts['colour'] @ LUMINANCE)[box].mean():.3f}  at {where[0]:.0f} {where[1]:.0f} {where[2]:.0f}"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("captures", type=Path)
    parser.add_argument("scene")
    parser.add_argument("out", type=Path)
    parser.add_argument("--camera", nargs="+", required=True)
    parser.add_argument("--arm", default="now")
    parser.add_argument("--white", type=float, default=128, help="nits (1 over the frame's pre-exposure)")
    parser.add_argument("--lamps", type=Path, help="point lights beside the frame's (probes_test.cpp, --more-lamps)")
    parser.add_argument(
        "--lamp-lift", help="how the lamps are lifted (replay_scene.py); without it by the build's rule"
    )
    parser.add_argument("--eye", type=float, help="how many times the day is shown; without it as the eye adjusts")
    parser.add_argument("--again", action="store_true", help="keep the arm's pictures that stand already")
    parser.add_argument("--at", nargs="*", default=[])
    args = parser.parse_args()
    rows = []
    for i, parts in enumerate(trace(args)):
        rest = parts["sun"] + parts["lamps"] + parts["rest"]
        raised = parts["eye"][..., :1]
        lights = [parts["colour"] * (rest + parts["day"] * times) for times in (1, raised)]
        rows.append([shown(light / args.white) for light in lights])
        means = [(np.minimum(light / args.white, 1) @ LUMINANCE).mean() for light in lights]
        dark = [100 * ((light @ LUMINANCE) < 0.25).mean() for light in lights]
        print(
            f"{args.arm}, camera {i}: the eye x{parts['eye'][..., 1].max():.2f}; the picture's mean {100 * means[0]:.1f}% "
            f"of white, {100 * means[1]:.1f}% to that eye; black on {dark[0]:.1f}%, {dark[1]:.1f}%"
        )
        if i == 0:
            tell(args.at, parts)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(to_png(np.concatenate([np.concatenate(row, 1) for row in rows], 0))).save(args.out)


if __name__ == "__main__":
    main()
