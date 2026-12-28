"""Time variants of the bounced light's shaders on the saved scenes, or judge their light, against the build's own.

    python tools/time_variants.py SPEC.py NAME [SCENE...] [--form pt|ptq|rt|rtq] [--light FRAMES]

SPEC.py is as tools/shader_variants.py takes it. Its variants are compiled into build/variants/NAME, once: after a change
of the sources use another NAME. Then the scenes (the four of the saved set: the cabin's faces, Kalm, the ship's deck,
the street) one after another, each in build/variants/NAME-SCENE. --form: one of the player's four modes, ray tracing's
Performance (rt) without it; what is quick in one can be slow in another. Two copies of the same code come out up to
0.2 ms apart: give the spec a variant without edits, and believe no less than that. With --light each variant's light
over that many frames against the one named "reference", else against the build's. With the game closed, probes_test
built.
"""

import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

import shader_variants

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/rdc"))
from replay_capture_set import SCENE_CHAINS  # noqa: E402

SCENES = ["face", "kalm", "ship", "street"]
LINES = re.compile(r"Variant |Marks timing|FAIL|failed|\b[Ee]rrors?\b")


def replay(captures, scene, log, variants, form, light):
    cmd = [sys.executable, ROOT / "tools/rdc/replay_scene.py", captures / scene, "player", "--log", log]
    cmd += ["--player-variants", variants, "--rr-form", form]
    cmd += ["--player-own-rays", str(light)] if light else ["--player-profile"]
    for chain in SCENE_CHAINS.get(scene, []):
        cmd += ["--more", captures / f"{scene}-g{chain}"]
    if scene == "face":  # (the set of a ride hides its environment: another frame's in its place)
        cmd += ["--environment", captures / "kalm"]
    draws = captures / f"{scene}-world-draws"
    if draws.is_dir():
        cmd += ["--draws", draws]
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, errors="replace", timeout=1200)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("spec", type=Path)
    parser.add_argument("name")
    parser.add_argument("scenes", nargs="*", metavar="SCENE", help="face, kalm, ship, street: all of them by default")
    parser.add_argument("--form", choices=("pt", "ptq", "rt", "rtq"), default="rt")
    parser.add_argument("--light", type=int, metavar="FRAMES", help="judge the variants' light over that many frames")
    parser.add_argument("--captures", type=Path, default=ROOT.parent / "captures/guided-rt")
    args = parser.parse_args()
    if unknown := set(args.scenes) - set(SCENES):
        parser.error(f"no such scene: {', '.join(sorted(unknown))}")
    variants = ROOT / "build/variants" / args.name
    if not variants.is_dir() and shader_variants.build(args.spec.resolve(), variants):
        return 1
    failed = 0
    for scene in args.scenes or SCENES:
        log = variants.with_name(f"{args.name}-{scene}-{args.form}{'-light' if args.light else ''}")
        if log.exists():
            shutil.rmtree(log)
        start = time.monotonic()
        done = replay(args.captures.resolve(), scene, log, variants, args.form, args.light)
        said = log / "player.txt"
        text = (said.read_text("utf-8", "replace") if said.is_file() else "") + done.stdout + done.stderr
        print(f"== {scene} {args.form} (exit {done.returncode}, {time.monotonic() - start:.0f} s)")
        print("\n".join(dict.fromkeys(line for line in text.splitlines() if LINES.search(line))), flush=True)
        failed += done.returncode != 0
    return int(failed != 0)


if __name__ == "__main__":
    sys.exit(main())
