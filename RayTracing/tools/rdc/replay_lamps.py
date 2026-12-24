"""Check the CPU light capture and retained-light lists against three fresh frames.

Use three rdc_lights.py directories under one FOLDER. The first scene is Kalm.
Supply its matching View (cb_Mesh_View.bin or cb_Compute_View.bin).
The last frame drives the dense and over-capacity tests.
"""

import argparse
import json
import math
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def radial_draws(scene):
    """Independent labels from the drawn light volumes, without parsing shader code."""
    draws = json.loads((scene / "lights.json").read_text(encoding="utf-8"))
    lights = []
    radial = set()
    refused = set()
    for draw in draws:
        ps = draw["ps"].split()[-1]
        if draw["indices"] in (3, 4):
            refused.add(ps)
            continue
        # Point light sphere and spotlight cone.
        if draw["indices"] not in (1296, 2376) or "StencilingGeometryPosAndScale" not in draw["vs_$Globals"]:
            raise ValueError(f"Unknown light volume in {scene} at {draw['eid']}")
        radial.add(ps)
        uniform = draw["ps_DeferredLightUniforms"]
        position = uniform["DeferredLightUniforms_Position"]
        inv = uniform["DeferredLightUniforms_InvRadius"][0]
        if inv <= 0 or not all(math.isfinite(x) for x in (*position, inv)):
            raise ValueError(f"Invalid light in {scene} at {draw['eid']}")
        if not any(math.dist(position, p) <= 1 and math.isclose(inv, r, rel_tol=0.001) for p, r in lights):
            lights.append((position, inv))
    if not radial or not refused or radial & refused or len(lights) < 7:
        raise ValueError(f"Need distinct radial and non-radial shaders and at least seven lamps in {scene}")
    return [scene.name, str(len(lights)), ",".join(sorted(radial))]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("view", type=Path)
    parser.add_argument("scenes", nargs=3)
    args = parser.parse_args()
    replay = []
    for name in args.scenes:
        replay.extend(radial_draws(args.folder / name))
    command = [
        ROOT / "build/lamps_test.exe",
        ROOT.parent / "third_party/dxc/release/bin/x64",
        args.folder.resolve(),
        "--replay",
        args.view.resolve(strict=True),
        *replay,
    ]
    return subprocess.run(command, cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
