"""Screen three candidate material estimates against the current one on one Chapter 12 flight.

cabin_trial.py FOLDER --replay PLAN.json builds a temporary Combined add-on and runs the flight.
cabin_trial.py FOLDER remeasures it. See tools/README.md for the square layout and limits.
"""

import argparse
import json
import shutil
import subprocess
import time
from pathlib import Path

import cabin_motion as motion
import check_place
import game
import installed_ini
import numpy as np
import route_ab

ROOT = motion.cabin.ROOT
TREE = ROOT / "build/cabin-trial"
ANCHOR = "const float3 estimate = known.w > 0 ? known.rgb / known.w : kNeutralAlbedo;"
UPDATE = "if (known.w > 0) diff_rad = max(0, diff_rad + (estimate - kNeutralAlbedo) * unlearned);"


def shader(source, cases, rotation):
    if source.count(ANCHOR) != 1 or source.count(UPDATE) != 1:
        raise ValueError("PathIndirectChar changed. Check the material estimate before running trials.")
    if (
        not isinstance(cases, dict)
        or len(cases) != 3
        or "current" in cases
        or not all(k and isinstance(v, str) and v.strip() for k, v in cases.items())
    ):
        raise ValueError("Expected three named HLSL expressions beside current")
    # Two-by-two pattern of 64 display pixel squares. Work in view coordinates before upscaling.
    code = [
        "const uint2 square = id * uint2(3840, 2160) / (rect_size * 64u);",
        f"const uint trial = ((square.x & 1u) | ((square.y & 1u) << 1)) ^ {rotation}u;",
        # The same material must weight the diffuse light and the skin reflection correction.
        ANCHOR.removeprefix("const "),
    ]
    for i, expr in enumerate(cases.values(), 1):
        code.append(f"if (trial == {i}u) estimate = ({expr});")
    update = UPDATE.replace("known.w > 0", "trial != 0u || known.w > 0")
    return source.replace(ANCHOR, "\n  ".join(code)).replace(UPDATE, update)


def replay(folder, cases, rotation):
    source = (ROOT / "RayTracing/src/path_indirect.hlsl").read_text(encoding="utf-8")
    trial = shader(source, cases, rotation)
    folder.mkdir(parents=True)
    TREE.mkdir(exist_ok=True, parents=True)
    (folder / "trial.json").write_text(json.dumps({"cases": cases, "rotation": rotation}, indent=2))
    (folder / "trial.hlsl").write_text(trial, encoding="utf-8")
    shutil.copyfile(folder / "trial.hlsl", TREE / "trial.hlsl")
    subprocess.run(
        [
            "pwsh",
            "-NoProfile",
            "-File",
            "build.ps1",
            "FF7RebirthMods",
            "-CabinTrial",
            "-Log",
            str(folder / "build.log"),
        ],
        cwd=ROOT,
        check=True,
        timeout=240,
    )
    name = Path(route_ab.ADDON).name
    shutil.copyfile(TREE / "Combined" / name, folder / name)
    if game.game_running() or game.read_marker().get("saves"):
        raise RuntimeError("Game running or a previous session needs restoring")
    installed = Path(route_ab.GAME_ROOT) / route_ab.ADDON
    backup = check_place.BACKUPS / time.strftime("%Y-%m-%d-%H%M%S-before-cabin-trial")
    backup.mkdir(parents=True)
    shutil.copy2(installed, backup / name)
    original_ini = Path(installed_ini.INI).read_bytes()
    change = route_ab.Changes([("swap", route_ab.ADDON, str(folder / name))], str(folder))
    try:
        change.apply()
        if not motion.replay(folder / "film", "pt"):
            raise RuntimeError("Trial flight failed")
    finally:
        if game.game_running():
            raise RuntimeError(f"Game still running. After close use route_ab.py {folder.parent} --restore")
        notes = change.undo()
        if (
            notes
            or installed.read_bytes() != (backup / name).read_bytes()
            or Path(installed_ini.INI).read_bytes() != original_ini
        ):
            raise RuntimeError(f"Check restoration against {backup}: {notes}")
        print("Restored installed add-on and settings", flush=True)


def scores(small, rotation):
    # Each site spans two display pixels. Exclude the border where upscaling mixes variants.
    h, w = small.shape[1:]
    y, x = np.ogrid[:h, :w]
    x = motion.EARLY[0] + 2 * x
    y = motion.EARLY[1] + 2 * y
    safe = (abs(x % 64 - 32) < 21) & (abs(y % 64 - 32) < 21)
    variant = ((x // 64 % 2) + 2 * (y // 64 % 2)) ^ rotation
    bright = motion.pulse_sites(small, 1, search=8, threshold=0.4) & safe
    masks = np.where(safe, variant, 4)

    def counts(area):
        return np.array([np.bincount(variant[frame], minlength=4) for frame in area])

    # Keep the old full crop for comparison. The pullback also has moving highlights at the edges.
    torso = np.zeros_like(safe)
    torso[motion.TORSO] = True
    return counts(bright), counts(bright & torso), np.bincount(masks[torso], minlength=5)[:4]


def measure(folder):
    plan = json.loads((folder / "trial.json").read_text())
    film = folder / "film"
    start, tests, _ = motion.open_shot(film)
    if tests or json.loads((film / "cabin.json").read_text())["every"] != 1:
        raise ValueError("Expected uninterrupted path-traced frames")
    raw, times = motion.read(film, "cabin", motion.EARLY, None, start)
    small = motion.small_nits(raw)
    whole, torso, sites = scores(small, plan["rotation"])
    keep = motion.torso_frames(times)
    if not len(keep) or times[0] > 0.75 or times[-1] < 1.9:
        raise ValueError("Missing part of the pullback")
    report(plan, times, whole, torso, sites, keep)


def report(plan, times, whole, torso, sites, keep):
    print("Variants in column order:", "current", *plan["cases"], "rotation", plan["rotation"])
    print("Torso samples per column", sites)
    print("Peak affected %", np.round(100 * torso[keep].max(axis=0) / sites, 2))
    print("Mean affected %", np.round(100 * torso[keep].mean(axis=0) / sites, 3))
    print("Frame   time    torso counts    full crop counts")
    for k in keep:
        if torso[k].max() >= 10:
            print(f"{k + 1:3d}  +{times[k + 1]:.3f}s   {torso[k]}   {whole[k]}")
    if torso[keep, 0].max() < 10:
        print("Inconclusive: no clear flash in the control squares")
    print("Different pixels in each column. Rotate before choosing. Verify on uninterrupted frames.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--replay", type=Path, metavar="PLAN.json")
    parser.add_argument("--rotate", type=int, choices=range(4), default=0)
    args = parser.parse_args()
    folder = args.folder.resolve()
    if args.replay:
        cases = json.loads(args.replay.read_text())
        print("Cabin squares (current, then candidates)", cases, "rotation", args.rotate, flush=True)
        replay(folder, cases, args.rotate)
    elif args.rotate:
        parser.error("Rotation is recorded at capture time. Use --rotate with --replay.")
    measure(folder)


if __name__ == "__main__":
    main()
