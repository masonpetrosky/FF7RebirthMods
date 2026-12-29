"""Check a new RenderDoc environment chain with independent CPU references, then the GPU manager.

First dump with rdc_meshdispatch.py, RDC_EIDS=streaming. Select a chain with
two groups, both with more than one level of detail. Also set RDC_MSOUT=1
for the comparison against mesh shader output (--rays). No historical dumps
are required. Paths in the generated survey are local to this PC.
"""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("--gbv", action="store_true")
    parser.add_argument("--rays", action="store_true", help="also compare against the game's mesh shader output")
    parser.add_argument("--draws", type=Path, help="include characters and props exported from the same frame")
    parser.add_argument("--hair", type=Path, help="full-frame G-buffer B to check dithered hair in close-ups")
    parser.add_argument("--reuse", action="store_true", help="reuse existing CPU exports without moving the dump")
    args = parser.parse_args()
    folder = args.dump.resolve()
    chain = json.loads((folder / "streaming.json").read_text(encoding="utf-8"))
    ids = [int(chain[k]) for k in ("culling", "lod", "meshlet", "base")]
    events = [folder / f"eid_{eid}" for eid in ids]
    survey = folder / "survey"
    cuts = folder / "cuts.json"
    triangles = folder / "triangles.txt"
    decode = folder / "decode"
    rays = folder / "rays"
    if not args.reuse:
        env = dict(os.environ, CHAIN=",".join(map(str, ids[:3])))
        exports = [
            ("survey", [*events, survey]),
            ("cut", [folder, cuts]),
            ("chain", [cuts, events[3], triangles]),
            ("decode", [events[3], decode]),
        ]
        if args.rays:
            exports.append(("rt", [events[3], rays]))
        for name, params in exports:
            subprocess.run([sys.executable, HERE / f"export_{name}_reference.py", *params], env=env, check=True)
    options = ["--gbv"] if args.gbv or os.environ.get("FF7RT_REQUIRE_GBV") == "1" else []
    fixtures = cuts.with_suffix("")
    manager = [survey, fixtures, triangles, folder, events[3] / "cb_Mesh_View.bin"]
    if args.draws:
        manager.extend(["--draws", args.draws.resolve()])
    if args.hair:
        if not args.draws:
            parser.error("--hair requires --draws")
        manager.extend(["--hair", args.hair.resolve()])
    tests = [
        ("survey", [survey]),
        ("cut", [fixtures]),
        ("decode", [decode, "--cull", fixtures]),
    ]
    if args.rays:
        tests.append(("rt", [rays]))
    tests.append(("manager", manager))
    # The same groups held by the game and not drawn: built all the same (docs/recon.md, "The level at once").
    tests.append(("manager", [*manager, "--held"]))
    for name, params in tests:
        print(f"Replaying {name} on {ids}", flush=True)
        result = subprocess.run([ROOT / "build" / f"{name}_test.exe", *params, *options], cwd=ROOT)
        if result.returncode:
            return result.returncode
    return 0


if __name__ == "__main__":
    sys.exit(main())
