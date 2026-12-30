"""Compile variants of the bounced light's shaders, to be timed by turns in one process.

A spec is a Python file with a dict VARIANTS, a variant each:

    VARIANTS = {
        "updates": {"edits": [("indirect/probe_diagnostics.hlsli", "kAfreshUpdates = 4", "kAfreshUpdates = 8")]},
        "least4": {"defines": ["MOVING_LEAST=4"], "passes": ["PathIndirectChar", "MovingUpdate"]},
        "own_rays": {"bounce_test": 1024, "passes": []},
        "each_its_ray": {"pairs": 0, "passes": []},
        "old_but_added": {"edits": OLD, "pass_edits": {"PathAdded": []}, "passes": ["PathIndirectChar", "PathAdded"]},
    }

`edits`: (file of src, text in it once, what takes its place); `defines`; `passes`: the compute passes to compile (the
shader() lines of CMakeLists.txt, without the k), PASSES by default; `pass_edits`: those of a pass in the place of
`edits`; `bounce_test`: probes::SetBounceTest's bits; `pairs`: probes::SetSceneryPairs. The sources stay as they are:
each variant is compiled from a copy. Passes that run side by side hide each other's cost: what one costs shows when the
rest is as it was (docs/lighting-tests.md). Then, with the game closed:

    python tools/shader_variants.py SPEC.py OUT
    python tools/rdc/replay_scene.py ../captures/guided-rt/kalm player --player-variants OUT --log LOG ... [--more ...]

--player-profile times the build's own code and every variant on the scene (tests/probes_player_arms_test.cpp);
--player-own-rays FRAMES in its place judges their light. tools/time_variants.py runs both steps over the saved
scenes.
"""

import argparse
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PASSES = ["PathIndirectPairs", "PathIndirectChar", "MovingUpdate"]


def recipes():
    """Each compute pass's file, profile, entry and defines, by its symbol without the k."""
    text = (ROOT / "CMakeLists.txt").read_text("utf-8")
    found = {}
    for line in re.findall(r"^shader\(k(\w+ [^)#]+)\)", text, re.M):
        name, file, profile, entry, *defines = line.split()
        if profile.startswith("cs_"):
            found[name] = (file, profile, entry, defines)
    return found


def compiler():
    cache = (ROOT / "build/CMakeCache.txt").read_text("utf-8")
    found = re.search(r"^DXC_EXE:FILEPATH=(.+)$", cache, re.M)
    if not found:
        raise SystemExit("build/CMakeCache.txt names no DXC: run build.ps1 first")
    return found[1].strip()


def edit_path(folder: Path, name: str | Path) -> Path:
    """Resolve a subsystem path or an older unambiguous basename in the copied source tree."""
    name = Path(name)
    if name.is_absolute() or name.drive or ".." in name.parts:
        raise SystemExit(f"{name}: expected a path relative to src/")
    path = folder / name
    if len(name.parts) == 1:
        matches = [p for p in folder.rglob("*") if p.name == name.name and p.is_file()]
        if len(matches) != 1:
            raise SystemExit(f"{name}: specify a unique path relative to src/")
        path = matches[0]
    if not path.is_file() or not path.resolve().is_relative_to(folder.resolve()):
        raise SystemExit(f"{name}: no such file in the source copy")
    return path


def copy_with(edits, folder):
    shutil.copytree(ROOT / "src", folder, ignore=shutil.ignore_patterns("*.cpp"))
    for name, old, new in edits:
        path = edit_path(folder, name)
        text = path.read_text("utf-8").replace("\r\n", "\n")
        # Older experiments named the umbrella before its implementation was split.
        if path.name in {"probes_common.hlsli", "probes.hlsl"} and old not in text:
            sections = re.findall(r'^#include "(indirect/probes?_\w+\.hlsli)"', text, re.M)
            candidates = [edit_path(folder, section) for section in sections]
            matches = [p for p in candidates if old in p.read_text("utf-8")]
            if len(matches) != 1:
                raise SystemExit(f"{name}: expected one matching probe section, found {len(matches)}")
            path = matches[0]
            text = path.read_text("utf-8")
        if text.count(old) != 1:
            raise SystemExit(f"{name}: the text to replace is there {text.count(old)} times, not once: {old[:80]!r}")
        path.write_text(text.replace(old, new), "utf-8", newline="\n")


def compile_pass(dxc, source, recipe, defines, out):
    file, profile, entry, own = recipe
    cmd = [dxc, "-nologo", "-T", profile, "-E", entry, "-O3", "-HV", "2021", "-I", source]
    for define in [*own, *defines]:
        cmd += ["-D", define]
    done = subprocess.run([*cmd, "-Fo", out, source / file], capture_output=True, text=True, timeout=600)
    return done.returncode, (done.stdout + done.stderr).strip()


def build(spec, out, only=()):
    variants = {k: v for k, v in runpy.run_path(str(spec))["VARIANTS"].items() if not only or k in only}
    known, dxc = recipes(), compiler()
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        raise SystemExit(f"{out} is not empty")
    failed = 0
    with tempfile.TemporaryDirectory(prefix="variants-") as temp, ThreadPoolExecutor(8) as pool:
        jobs = []
        for name, variant in variants.items():
            source = Path(temp) / name / "src"
            copy_with(variant.get("edits", ()), source)
            sources = {}
            for wanted, edits in variant.get("pass_edits", {}).items():
                sources[wanted] = Path(temp) / name / wanted
                copy_with(edits, sources[wanted])
            (out / name).mkdir()
            for number in ("bounce_test", "pairs"):
                if number in variant:
                    (out / name / f"{number}.txt").write_text(str(variant[number]), "utf-8")
            for wanted in variant.get("passes", PASSES):
                target = out / name / f"{wanted}.dxil"
                own = sources.get(wanted, source)
                job = pool.submit(compile_pass, dxc, own, known[wanted], variant.get("defines", ()), target)
                jobs.append((name, wanted, job))
        for name, wanted, job in jobs:
            code, said = job.result()
            failed += code != 0
            if code != 0 or said:
                print(f"{name} {wanted}: {'FAILED' if code else 'said'}\n{said}")
    print(f"{len(variants)} variants in {out}{f', {failed} FAILED' if failed else ''}")
    return failed


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("spec", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("only", nargs="*", help="these variants alone")
    args = parser.parse_args()
    return int(bool(build(args.spec.resolve(), args.out.resolve(), args.only)))


if __name__ == "__main__":
    sys.exit(main())
