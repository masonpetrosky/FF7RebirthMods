"""Replay SampleGI and its composite from a current RenderDoc capture.

Set RDC_EIDS=ambient and run rdc_meshdispatch.py inside RenderDoc first.
Pass that dump directory here. The game's shaders and textures stay local.
The optional --gbv switch enables D3D12 GPU-based validation.
"""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dump", type=Path)
    parser.add_argument("--gbv", action="store_true")
    parser.add_argument(
        "--guided", action="store_true", help="test the player modes only, including the reflection clones"
    )
    args = parser.parse_args()
    folder = args.dump.resolve()
    pair = json.loads((folder / "ambient.json").read_text(encoding="utf-8"))
    cache = (ROOT / "build" / "CMakeCache.txt").read_text(encoding="utf-8")
    dxc = Path(next(s for s in cache.splitlines() if s.startswith("DXC_EXE:FILEPATH=")).split("=", 1)[1])
    manifests = {}
    for key in ("sample", "composite"):
        dump = folder / f"eid_{int(pair[key])}"
        subprocess.run([sys.executable, HERE / "export_dispatch_reference.py", dump], check=True)
        manifests[key] = dump / "manifest.txt"
    cmd = [
        ROOT / "build" / "composite_test.exe",
        dxc.parent,
        manifests["composite"],
        "--sample",
        manifests["sample"],
        "--mesh",
        folder / "shader_Mesh.bin",
    ]
    if args.guided:
        cmd.append("--guided")
    if args.gbv or os.environ.get("FF7RT_REQUIRE_GBV") == "1":
        cmd.append("--gbv")
    return subprocess.run(cmd, cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
