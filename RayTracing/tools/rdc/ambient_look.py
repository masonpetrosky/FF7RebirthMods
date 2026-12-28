"""A saved frame under our ambient light and the game's, side by side and in numbers, without starting the game.

    ambient_look.py FOLDER SCENE OUT.png [--arm NAME[:BITS] ...] [--mode pt|ptq|rt|rtq ...] [--box X0,Y0,X1,Y1 ...]

SCENE is kalm, ship, street or face, FOLDER the captures (replay_capture_set.py's). Each arm replays the player's lighting on
the frame (probes_test's --images) with those test bits of path_indirect.hlsl and lets the player's clone of the game's
composite put it on the picture (composite_test's --shown); an arm whose pictures stand already is not replayed again
(--again). OUT.png has a row a box and a column a picture: the game's, then each arm's modes.
Printed for each kind of surface: the ambient light it gets, over the game's; hair by which way it faces.
Run with Documents\\Tools\\Python\\analysis (numpy, Pillow), the game closed.
"""

import argparse
import json
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
from pfm_png import read_pfm  # noqa: E402
from replay_capture_set import scene_test  # noqa: E402

LUMINANCE = np.array([0.2126, 0.7152, 0.0722])
MODELS = {"skin": (3, 5), "hair": (7,), "cloth": (8,), "eyes": (9,), "the rest": (1, 2, 6)}


def unorm10(raw, h, w):
    v = np.frombuffer(raw.tobytes(), np.uint32)[: h * w].reshape(h, w)
    return np.stack([(v >> s) & 1023 for s in (0, 10, 20)], -1) / 1023 * 2 - 1


class Frame:
    """What the game's composite read: models, the painted shade, and where each pixel looks."""

    def __init__(self, dump):
        self.folder = dump / f"eid_{json.loads((dump / 'ambient.json').read_text())['composite']}"
        bindings = {b["name"]: b for b in json.loads((self.folder / "bindings.json").read_text())}

        def texels(name):
            meta = json.loads((self.folder / bindings[name]["file"]).read_text())
            self.height, self.width = meta["height"], meta["width"]
            return np.fromfile(self.folder / meta["files"][0]["file"], np.uint8)

        a = unorm10(texels("GBufferATexture"), self.height, self.width)
        h, w = self.height, self.width
        d = texels("GBufferDTexture")[: h * w * 4].reshape(h, w, 4)[..., [2, 1, 0]] / 255.0 * 2 - 1
        self.model = texels("GBufferBTexture")[: h * w * 4].reshape(h, w, 4)[..., 3] & 15
        c = texels("GBufferCTexture")[: h * w * 4].reshape(h, w, 4) / 255.0
        self.shade = c[..., 3]
        self.colour = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)[..., [2, 1, 0]]
        view = np.fromfile(self.folder / "cb_Compute_View.bin", np.float32)
        self.pre_exposure = float(view[2628 // 4])
        clip = view[768 // 4 : 768 // 4 + 16].reshape(4, 4)
        y, x = np.mgrid[0:h, 0:w]
        ndc = np.stack([(x + 0.5) / w * 2 - 1, 1 - (y + 0.5) / h * 2, np.full((h, w), 0.01), np.ones((h, w))], -1)
        point = ndc @ clip
        to = view[1216 // 4 : 1216 // 4 + 3] - point[..., :3] / point[..., 3:]
        to /= np.linalg.norm(to, axis=-1, keepdims=True)
        out = d / np.maximum(np.linalg.norm(d, axis=-1, keepdims=True), 1e-6)
        self.out_of_head = (out * to).sum(-1)  # hair: 1 where the way out of the head is toward the eye
        self.across = (a * to).sum(-1)

    def coloured(self, rgb):
        """A composite's picture with the skin's own colour: the game puts that on after it, before DLSS."""
        return np.where(np.isin(self.model, MODELS["skin"])[..., None], rgb * self.colour, rgb)


def replay(root, scene, name, bits, again, options=()):
    log = ROOT / "build" / "ambient_look" / f"{scene}-{name}"
    if not again and (log / f"{scene}.player" / "player_pt_artists.pfm").exists():
        return log
    log.mkdir(parents=True, exist_ok=True)
    # (The Chapter 12 cabin: no mesh shader draws its props, and nothing else in view belongs to the level.)
    level = ("--environment", root / "kalm") if scene == "face" else ()
    key, cmd = scene_test(root, log, scene, "player", "player", *level)
    (log / key).mkdir(exist_ok=True)
    cmd = [str(c) for c in cmd if c != "--gbv"] + ["--player-images", "--pt-test-bits", str(bits), *options]
    done = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, errors="replace")
    (log / "run.txt").write_text(done.stdout + done.stderr, encoding="utf-8")
    print(f"{scene} {name}: the replay ended with {done.returncode} ({log / 'run.txt'})")
    return log


def compose(frame, log, scene, mode):
    """The scene before the composite, the game's, and ours: linear RGB in nits."""
    out = log / f"look_{mode}"
    light = log / f"{scene}.player" / f"player_{mode}_light.pfm"
    dxc = next(s for s in (ROOT / "build" / "CMakeCache.txt").read_text().splitlines() if s.startswith("DXC_EXE:"))
    cmd = [ROOT / "build" / "composite_test.exe", Path(dxc.split("=", 1)[1]).parent, frame.folder / "manifest.txt"]
    cmd += ["--shown", light, *(light.with_name(f"player_{mode}_{part}.pfm") for part in ("mirrored", "artists")), out]
    done = subprocess.run([str(c) for c in cmd], cwd=ROOT, capture_output=True, text=True, errors="replace")
    if done.returncode != 0:
        raise SystemExit(f"composite_test: {done.stdout}{done.stderr}")
    return [read_pfm(f"{out}_{part}.pfm") for part in ("before", "game", "ours")]


def by_squares(rgb, at, side=4):
    """The mean of the pixels `at` in each square of the picture that is at least half of them."""
    h, w = (n // side for n in at.shape)

    def total(x):
        return x[: h * side, : w * side].reshape(h, side, w, side, -1).sum((1, 3))

    count = total(at)[..., 0]
    full = 2 * count >= side * side
    return total(rgb * at[..., None])[full] / count[full][:, None]


def numbers(frame, before, game, ours, title):
    a, b = np.maximum(game - before, 0), np.maximum(ours - before, 0)
    print(title)
    for label, models in MODELS.items():
        at = np.isin(frame.model, models) & ((a @ LUMINANCE) > 1e-3)
        if at.sum() < 300:
            continue
        shade = frame.shade[at]
        rows = {"all": np.ones(shade.shape, bool)}
        rows["darkest painted quarter"] = shade <= np.percentile(shade, 25)
        if label == "hair":
            out = frame.out_of_head[at]
            rows |= {"away": out < -0.3, "sideways": np.abs(out) <= 0.3, "toward the eye": out > 0.3}
        text = []
        for row, of in rows.items():
            if of.sum() < 50:
                continue
            g, o = a[at][of].mean(0), b[at][of].mean(0)
            rgb = " ".join(f"{x:.2f}" for x in o / np.maximum(g, 1e-9))
            text.append(f"{row} {o @ LUMINANCE / (g @ LUMINANCE):.2f} ({rgb}; {g @ LUMINANCE:.0f} nits)")
        print(f"  {label:9s} {int(at.sum()):7d} px, ours over the game's: " + ", ".join(text))
        if label == "skin":
            # (By squares: Ray Reconstruction takes out our light's noise, and a pixel that the noise alone lifts over
            # white is not burnt out.)
            most = [by_squares(frame.coloured(x), at).max(-1) * frame.pre_exposure for x in (game, ours)]
            text = [
                f"{100 * (x > 1).mean():.1f}% (its brightest tenth from {np.percentile(x, 90):.2f} of white)"
                for x in most
            ]
            print(f"  {'':9s} burnt out, by the strongest colour: {text[0]} in the game's, {text[1]} in ours")


def shown(rgb, scale):
    x = np.maximum(rgb, 0) * scale
    x = x / (1 + x)
    return (np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(x, 1 / 2.4) - 0.055) * 255 + 0.5).astype(np.uint8)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("scene", choices=("kalm", "ship", "street", "face"))
    parser.add_argument("out", type=Path)
    parser.add_argument("--arm", action="append", metavar="NAME[:BITS]")
    parser.add_argument("--mode", action="append", choices=("pt", "ptq", "rt", "rtq"))
    parser.add_argument("--box", action="append", metavar="X0,Y0,X1,Y1", help="what to show, in the frame's pixels")
    parser.add_argument("--gain", type=float, default=1.0)
    parser.add_argument("--height", type=int, default=480, help="of a row, in the picture's pixels")
    parser.add_argument("--again", action="store_true")
    parser.add_argument("--option", action="append", default=[], help="for replay_scene.py: --option=--day-raise=6,1.2")
    args = parser.parse_args()
    frame = Frame(args.folder.resolve() / f"{args.scene}-ambient")
    columns, first = [], True
    for arm in args.arm or ["now"]:
        name, _, bits = arm.partition(":")
        log = replay(args.folder.resolve(), args.scene, name, int(bits or 0), args.again, args.option)
        for mode in args.mode or ["pt"]:
            before, game, ours = compose(frame, log, args.scene, mode)
            numbers(frame, before, game, ours, f"{args.scene}, {name}, {mode}:")
            if first:
                columns.append(("the game", frame.coloured(game)))
                first = False
            columns.append((f"{name} {mode}", frame.coloured(ours)))
    boxes = [[int(v) for v in box.split(",")] for box in args.box or [f"0,0,{frame.width},{frame.height}"]]
    rows = []
    for x0, y0, x1, y1 in boxes:
        tiles = []
        for title, rgb in columns:
            tile = Image.fromarray(shown(rgb[y0:y1, x0:x1], frame.pre_exposure * args.gain))
            tile = tile.resize((round(args.height * (x1 - x0) / (y1 - y0)), args.height), Image.Resampling.LANCZOS)
            ImageDraw.Draw(tile).text((8, 6), title, fill=(255, 255, 255), stroke_width=2, stroke_fill=(0, 0, 0))
            tiles.append(np.asarray(tile))
        rows.append(np.concatenate(tiles, 1))
    width = max(r.shape[1] for r in rows)
    rows = [np.pad(r, ((0, 0), (0, width - r.shape[1]), (0, 0))) for r in rows]
    Image.fromarray(np.concatenate(rows, 0)).save(args.out)
    print(args.out)


if __name__ == "__main__":
    main()
