"""A saved frame under the player's light through the real Ray Reconstruction, without the game: is the picture still?

    rr_look.py FOLDER SCENE OUT.png [--arm NAME[=PROBES_TEST.exe] ...] [--form pt|ptq|rt|rtq] [--history K]

SCENE is kalm, ship or street, FOLDER the captures (replay_capture_set.py's). Each arm lights the frame anew so many
times (probes_test's --rr-frames with the player's lamps, day and rooms) and NPC Motion's rr_frames.exe gives those to
the library that the game runs, as the game would with its camera still. --history K: it forgets every K frames, the
stand-in for a moving camera. The game's own lamps are in the picture as the game drew them; path tracing's own direct
light is not.
OUT.png has the picture of each arm, and under it the same place 32 frames of the light before Ray Reconstruction give.
Printed for each kind of surface:
  level     the picture over the mean of what went in
  flickers  how far a pixel of the 4K picture strays from one frame to the next, of its light: the median, and of
            64 x 64 pixels together (what one sees as boiling)
  blotches  how far 64 x 64 pixels are off that mean, less the level
  off       with --truth: how far each frame's squares of 8, 32 and 64 pixels are off a long run's light, less the level.
            Light that is kept from frame to frame flickers little and may still be wrong: this says how wrong.
A light of ours that keeps something from frame to frame has to forget it on the same frames as --history has Ray
Reconstruction forget: a place newly seen is new to both. Where ours alone remembered, reused samples looked 35-50%
calmer than plain rays; where both forgot they were worse (docs/recon.md, "Reused samples of the bounced light").
--keep-mean FILE.npy writes the mean of what went in, for a --truth: many frames of the plain rays.
Run with Documents\\Tools\\Python\\analysis (numpy, OpenCV, Pillow), the game closed.
"""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from ambient_look import LUMINANCE, MODELS, Frame, shown  # noqa: E402
from replay_capture_set import scene_test  # noqa: E402

GAME = Path("C:/Program Files (x86)/Steam/steamapps/common/FINAL FANTASY VII REBIRTH/End/Binaries/Win64")
LAST = 8  # so many frames are judged


def r11(file):
    """R11G11B10_FLOAT texels, 3840 x 2160, as float32."""
    v = np.fromfile(file, np.uint32)
    half = np.stack([(v & 0x7FF) << 4, (v >> 11 & 0x7FF) << 4, (v >> 22) << 5], -1).astype(np.uint16)
    return half.view(np.float16).reshape(2160, 3840, 3).astype(np.float32)


def bound(frame, name):
    for b in json.loads((frame.folder / "bindings.json").read_text()):
        if b["name"] == name:
            return frame.folder / json.loads((frame.folder / b["file"]).read_text())["files"][0]["file"]
    raise SystemExit(f"no {name} in {frame.folder}")


def run(cmd, log, **more):
    done = subprocess.run([str(c) for c in cmd], cwd=ROOT, capture_output=True, text=True, errors="replace", **more)
    log.write_text(done.stdout + done.stderr, encoding="utf-8")
    if done.returncode != 0:
        raise SystemExit(
            f"{Path(cmd[0]).name} ended with {done.returncode}: {log}\n{(done.stdout + done.stderr)[-700:]}"
        )


def through(root, scene, frame, arm, exe, args):
    """The last frames that Ray Reconstruction gives, and the mean of what it was given (pre-exposed)."""
    log = ROOT / "build" / "rr_look" / f"{scene}-{arm}-{args.form}{f'-h{args.history}' if args.history else ''}"
    log.mkdir(parents=True, exist_ok=True)
    key, cmd = scene_test(root, log, scene, "player", "player")
    cmd = [str(c) for c in cmd if c != "--gbv"] + ["--rr-frames", str(args.frames), "--rr-form", args.form]
    env = dict(os.environ)
    if exe:
        env["PROBES_TEST"] = exe
    run([*cmd, *args.option], log / "run.txt", env=env)
    frames = log / key / "frames"
    colors = sorted(frames.glob("color_*.bin"))
    mean = np.zeros((1080, 1920, 3), np.float32)
    for file in colors:
        light = np.fromfile(file, np.float16).reshape(1080, 1920, 4)
        light[..., :3] = frame.coloured(light[..., :3].astype(np.float32))
        light.tofile(file)
        mean += light[..., :3]
    mean /= len(colors)
    save = (
        [k for k in range(args.history, args.frames + 1, args.history)][-LAST:]
        if args.history
        else list(range(args.frames - LAST + 1, args.frames + 1))
    )
    cmd = [
        ROOT.parent / "build/NpcMotion/rr_frames.exe",
        GAME,
        log / "ngx",
        "--view",
        frame.folder / "cb_Compute_View.bin",
    ]
    cmd += ["--depth", bound(frame, "SceneDepthTexture"), "--gbuffer"]
    cmd += [bound(frame, f"GBuffer{c}Texture") for c in "ABC"]
    cmd += ["--frames-dir", frames, "--frames", args.frames, "--save", ",".join(map(str, save)), "--out", log / "rr"]
    if args.history:
        cmd += ["--reset-every", args.history]
    run(cmd, log / "rr.txt")
    given = [r11(log / f"rr_f{n:03d}.r11") for n in save]
    for file in [*colors, *frames.glob("hit_*.bin"), *log.glob("rr_f*.r11")]:
        file.unlink()
    return given, mean


def blocks(image, side):
    h, w = image.shape[0] // side * side, image.shape[1] // side * side
    return cv2.resize(image[:h, :w], (w // side, h // side), interpolation=cv2.INTER_AREA)


def off_truth(light, truth, at, side):
    """How far squares of `side` pixels of the frames `light` are off `truth` where `at` has them, less the level."""
    part = blocks(at.astype(np.float32), side // 2) > 0.9
    want = blocks(truth, side // 2)
    part &= want > np.percentile(want, 2)
    if part.sum() < 12:
        return None
    logs = [
        np.log(np.maximum(blocks(f, side)[: part.shape[0], : part.shape[1]][part], 1e-6) / want[part]) for f in light
    ]
    logs = np.stack(logs)
    return 100 * np.sqrt(np.mean(np.clip(logs - np.median(logs), -1, 1) ** 2))


def numbers(frame, given, mean, title, truth=None):
    light = np.stack([g @ LUMINANCE.astype(np.float32) for g in given])
    went_in = mean @ LUMINANCE.astype(np.float32)
    level, step = light.mean(0), np.abs(np.diff(light, axis=0)).mean(0)
    coarse = np.stack([blocks(f, 64) for f in light])
    coarse_in = blocks(went_in, 32)[: coarse.shape[1], : coarse.shape[2]]
    print(title)
    for label, models in {**MODELS, "all": tuple(range(1, 16))}.items():
        at = np.isin(frame.model, models)
        if at.sum() < 3000:
            continue
        wide = cv2.resize(at.astype(np.uint8), (3840, 2160), interpolation=cv2.INTER_NEAREST) > 0
        part = blocks(at.astype(np.float32), 32)[: coarse.shape[1], : coarse.shape[2]] > 0.9
        text = f"  {label:9s} level {level[wide].mean() / went_in[at].mean():.3f}"
        text += f"  flickers {100 * np.median(step[wide] / np.maximum(level[wide], 1e-5)):.2f}%"
        text += f" (worst tenth {100 * np.percentile(step[wide] / np.maximum(level[wide], 1e-5), 90):.2f}%)"
        if part.sum() >= 12:
            mid = coarse.mean(0)[part]
            boil = np.abs(np.diff(coarse, axis=0)).mean(0)[part] / np.maximum(mid, 1e-6)
            off = np.log(np.maximum(mid, 1e-6) / np.maximum(coarse_in[part], 1e-6))
            text += f"; 64 x 64 {100 * np.median(boil):.2f}% (worst tenth {100 * np.percentile(boil, 90):.2f}%)"
            text += f"  blotches {100 * np.std(np.clip(off - np.median(off), -1, 1)):.1f}%"
        if truth is not None:
            offs = [off_truth(light, truth, at, side) for side in (8, 32, 64)]
            text += "  off " + ", ".join("-" if o is None else f"{o:.1f}%" for o in offs)
        print(text)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("scene", choices=("kalm", "ship", "street"))
    parser.add_argument("out", type=Path)
    parser.add_argument("--arm", action="append", metavar="NAME[=EXE]")
    parser.add_argument("--form", choices=("pt", "ptq", "rt", "rtq"), default="pt")
    parser.add_argument("--frames", type=int, default=48)
    parser.add_argument("--history", type=int, default=0)
    parser.add_argument(
        "--box", metavar="X0,Y0,X1,Y1", default="0,0,1920,1080", help="what to show, in the frame's pixels"
    )
    parser.add_argument("--height", type=int, default=720, help="of a picture")
    parser.add_argument("--gain", type=float, default=1.0)
    parser.add_argument("--keep-mean", type=Path, metavar="FILE.npy", help="write the mean of what the last arm put in")
    parser.add_argument("--truth", type=Path, metavar="FILE.npy", help="such a mean to judge the frames against")
    parser.add_argument("--option", action="append", default=[], help="for replay_scene.py: --option=--fill=0")
    args = parser.parse_args()
    root = args.folder.resolve()
    frame = Frame(root / f"{args.scene}-ambient")
    x0, y0, x1, y1 = (int(v) for v in args.box.split(","))
    columns = []
    for arm in args.arm or ["now"]:
        name, _, exe = arm.partition("=")
        given, mean = through(root, args.scene, frame, name, exe, args)
        truth = np.load(args.truth) @ LUMINANCE.astype(np.float32) if args.truth else None
        numbers(frame, given, mean, f"{args.scene}, {name}, {args.form}, {args.frames} frames:", truth)
        if args.keep_mean:
            np.save(args.keep_mean, mean)
        column = []
        for rgb, by, title in (
            (given[-1], 2, f"{name}, through Ray Reconstruction"),
            (mean, 1, f"{name}, what goes in, the mean"),
        ):
            tile = Image.fromarray(shown(rgb[y0 * by : y1 * by, x0 * by : x1 * by], args.gain))
            tile = tile.resize((round(args.height * (x1 - x0) / (y1 - y0)), args.height), Image.Resampling.LANCZOS)
            ImageDraw.Draw(tile).text((8, 6), title, fill=(255, 255, 255), stroke_width=2, stroke_fill=(0, 0, 0))
            column.append(np.asarray(tile))
        columns.append(np.concatenate(column, 0))
    Image.fromarray(np.concatenate(columns, 1)).save(args.out)
    print(args.out)


if __name__ == "__main__":
    main()
