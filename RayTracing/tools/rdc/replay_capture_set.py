"""Replay the Dec 23 native capture set. See docs/lighting-tests.md for the inputs.

Run from any directory on the recording PC. Pass the parent of kalm-stream,
ship-stream, street-stream and the other exports. This never launches the game
or RenderDoc. It needs the original paths in the local capture manifests.
"""

import argparse
import csv
import fnmatch
import json
import os
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

from replay_scene import add_cut_options, check_cut_options

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools"))
import shared_python  # noqa: F401  (what it runs needs numpy)

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = ROOT / "build"
DXC = ROOT.parent / "third_party/dxc/release/bin/x64"

# Culling, LOD, meshlet and base shader events, labelled from the event
# hierarchy and the bound buffers. Zero means no base export for this group.
CHAINS = {
    "kalm-stream": [(2323, 2353, 2375, 9521)],
    "street-stream": [(2124, 2154, 2176, 12455)],
    "kalm-groups": [
        (2201, 2231, 2253, 9506),
        (2434, 2464, 2486, 9553),
        (2556, 2586, 2608, 9568),
        (2810, 2843, 2865, 9615),
    ],
    "kalm-masked": [(3043, 3115, 3137, 9647), (3196, 3226, 3248, 0), (3435, 3465, 3487, 0)],
    "street-groups": [
        (1852, 1918, 1940, 12391),
        (2010, 2043, 2065, 12423),
        (2246, 2276, 2298, 12487),
        (2357, 2387, 2409, 12519),
        (2697, 2745, 2767, 12551),
        (2954, 2996, 3018, 12588),
        (3077, 3116, 3138, 0),
        (3208, 3259, 3281, 12620),
    ],
}


def pass_arguments(root):
    for folder, groups in CHAINS.items():
        for group in groups:
            for event, kind in zip(group, ("culling", "LOD", "meshlet", "base"), strict=True):
                if event:
                    shader = "Mesh" if kind == "base" else "Compute"
                    yield root / folder / f"eid_{event}/shader_{shader}.bin"
                    yield kind
    for folder, stage, label, ids in [
        ("kalm-masked", "Mesh", "masked", [3931, 3944, 3987]),
        ("street-groups", "Mesh", "masked", [3810, 3848, 3866]),
        ("kalm-groups", "Mesh", "shadow", [7109, 8185]),
        ("kalm-extra", "Mesh", "none", [6409]),
        ("kalm-extra", "Mesh", "shadow", [6827, 6979, 9051]),
        ("kalm-groups", "Compute", "none", [7160, 7193, 7214]),
    ]:
        for event in ids:
            yield root / folder / f"eid_{event}/shader_{stage}.bin"
            yield label


def cpu_checks(root):
    yield "pass", [BUILD / "pass_test.exe", DXC, *pass_arguments(root)]
    yield (
        "view_layout",
        [
            BUILD / "view_layout_test.exe",
            DXC,
            root,
            "--sources",
            "kalm-stream/eid_9521/shader_Mesh.bin",
            "kalm-layout/eid_11207/shader_Pixel.bin",
            "kalm-ambient/eid_11332/shader_Compute.bin",
            "kalm-layout/eid_10234/shader_Vertex.bin",
            "kalm-layout/eid_10212/shader_Vertex.bin",
            "kalm-layout/eid_1106/shader_Vertex.bin",
        ],
    )
    pipelines = sorted(p for p in root.glob("*-pipelines") if (p / "pipelines.txt").exists())
    yield "draw_pipelines", [BUILD / "draw_pipelines_test.exe", DXC, *pipelines]
    yield (
        "lamps",
        [
            sys.executable,
            HERE / "replay_lamps.py",
            root,
            root / "kalm-stream/eid_9521/cb_Mesh_View.bin",
            "kalm-lights",
            "street-lights",
            "ship-lights",
        ],
    )


def test(name, *args):
    return [BUILD / f"{name}_test.exe", *args, "--gbv"]


def gpu_checks(root):
    kalm = root / "kalm-stream"
    view = kalm / "eid_9521/cb_Mesh_View.bin"
    gbuffers = root / "kalm-ambient/eid_11363"
    gbuffer_b = gbuffers / "tex2323_s0_m0.bin"
    street = root / "street-stream"
    street_view = street / "eid_12455/cb_Mesh_View.bin"

    for scene in ("kalm", "street"):
        yield (
            f"{scene}.stream",
            [
                sys.executable,
                HERE / "replay_streaming.py",
                root / f"{scene}-stream",
                "--reuse",
                "--rays",
                "--gbv",
            ],
        )
    for scene, reference, folder, cb, cut in [
        ("street", "street-g1756", street, street_view, "street-flat/cuts"),
        (
            "ship",
            "ship-g1043",
            root / "ship-stream",
            root / "ship-stream/eid_9901/cb_Mesh_View.bin",
            "ship-stream/cuts_flat",
        ),
    ]:
        yield f"{scene}.flat", test("flat_group", root / reference, folder, cb, "--visible")
        yield f"{scene}.cut", test("cut", root / cut)
    for scene in ("kalm", "street", "ship"):
        yield f"{scene}.draws", test("draws", root / f"{scene}-draws")
    # Kalm has no LocalVF dispatch on the recorded view's depth buffer.
    for scene in ("street", "ship"):
        yield f"{scene}.world", test("draws", root / f"{scene}-world-draws")
    yield "kalm.survey", test("survey", kalm / "survey")
    yield "kalm.shadow_group", test("shadow_group", root / "kalm-shadow", kalm, view, "--outside", root / "kalm-outer")
    yield "kalm.sss_guide", test("sss_guide", root / "kalm-sss")
    yield (
        "kalm.manager",
        test(
            "manager",
            kalm / "survey",
            kalm / "cuts",
            kalm / "triangles.txt",
            kalm,
            view,
            "--draws",
            root / "kalm-draws",
            "--hair",
            gbuffer_b,
        ),
    )
    ao = test(
        "ao",
        kalm / "survey",
        kalm,
        view,
        root / "kalm-draws",
        gbuffers / "tex2318_s0_m0.bin",
        gbuffer_b,
        gbuffers / "tex2297_s0_m0.bin",
    )
    yield "kalm.ao", ao
    yield "kalm.ao_game", [*ao, "--game-radius"]
    # Too little scratch for a frame's people at once: their builds take turns, none left out.
    yield "kalm.little_scratch", [*ao, "--scratch", "16"]

    for scene, events in (("kalm", [3043, 3196, 3435]), ("street", [2697, 2954, 3077])):
        for event in events:
            name = f"{scene}-g{event}"
            yield f"{name}.masks", test("masks", root / name / "masked")
    masked = test("masked_scene", root / "street-g2954", street, street_view, "--groups")
    for extra in ["g1756", "g1852", "g2010", "stream/survey", "g2246", "g2357", "g2697", "g3077", "g3208"]:
        masked.extend(["--more", root / f"street-{extra}"])
    yield "street.masked_scene", masked
    yield "street.masked_split", [*masked, "--split-list"]

    for scene in ("kalm", "ship", "carts", "bridge", "river", "street", "face", "sand"):
        yield (
            f"{scene}.ambient",
            [sys.executable, HERE / "replay_ambient.py", root / f"{scene}-ambient", "--gbv"],
        )


SCENE_CHAINS = {
    "kalm": [2201, 2434, 2556, 2810, 3043, 3196, 3435],
    "ship": [1043, 1278, 1495, 1397, 1635],
    "street": [1756, *(row[0] for row in CHAINS["street-groups"])],
}


def scene_test(root, log, scene, case, name, *params, also=None, gbv=True):
    key = f"{scene}.{case}"
    cmd = [sys.executable, HERE / "replay_scene.py", root / scene, name]
    if also:
        cmd.append(also)
    cmd.extend(["--log", log / key])
    if gbv:
        cmd.append("--gbv")
    for chain in SCENE_CHAINS.get(scene, []):
        cmd.extend(["--more", root / f"{scene}-g{chain}"])
    if scene not in ("kalm", "face"):  # (whose props no mesh shader draws)
        cmd.extend(["--draws", root / f"{scene}-world-draws"])
    return key, [*cmd, *params]


def scene_checks(root, log):
    for scene in ("kalm", "street"):  # (the ship's 8,921 control points never want for room)
        yield scene_test(root, log, scene, "environment", "environment")
        yield scene_test(root, log, scene, "compact", "compact")
    for scene in SCENE_CHAINS:
        yield scene_test(root, log, scene, "albedo", "albedo")
        yield scene_test(root, log, scene, "player", "player")
    # The Chapter 12 cabin: faces and hair fill the view and the set flies, where our rays cost the most.
    yield scene_test(root, log, "face", "player", "player", "--environment", root / "kalm")
    # What stands for more rays, against them: the cells that go with what moves (the cabin) and the ray that two
    # pixels of scenery share (the street).
    own_rays = ("--player-own-rays", "32")
    # (The cabin's light finds the sun by few rays: over 32 frames hair came out anywhere from 5 to 8% off, over 128 at
    # 5.0 and 5.8% for two builds. So more frames, and none of the validation that face.player has already.)
    many = ("--player-own-rays", "128")
    yield scene_test(root, log, "face", "own_rays", "player", "--environment", root / "kalm", *many, gbv=False)
    yield scene_test(root, log, "street", "own_rays", "player", *own_rays)
    # Our scene five mips behind the game's: the rays' starts over our coarser copy (ray_lift.hlsl) keep the light.
    yield scene_test(root, log, "street", "stale", "player", "--player-stale", "5")
    # Cuts to the view, to other lamps and from another place: the light on people and doors in the second after.
    yield scene_test(root, log, "kalm", "cuts", "player", "--player-cuts", "6")
    for name in ("ao", "gi", "pt_reference", "probes_rr"):
        yield scene_test(root, log, "street", name, name)
    yield scene_test(root, log, "kalm", "local_shadow", "local_shadow")
    for scene, textured in (("kalm", "10569"), ("ship", "14578")):
        # Always write the HLSL planes in the same case as the independent
        # CPU comparison. A filtered run must never consume stale output.
        yield scene_test(
            root,
            log,
            scene,
            "direct_hlsl",
            "direct_light",
            "--temporary-planes",
            "--textured",
            textured,
            "--shadow-stop",
            "pt",
            "--shadows-only",
            also="direct_light_hlsl",
        )
        for preset in ("performance", "quality"):
            yield scene_test(
                root,
                log,
                scene,
                f"direct_{preset}",
                "direct_light",
                "--temporary-planes",
                "--textured",
                textured,
                "--shadow-stop",
                "pt",
                "--preset",
                preset,
            )


def check_gpu_idle():
    if os.name != "nt":
        raise SystemExit("Run on Windows with D3D12 and DXR")
    tasks = subprocess.check_output(["tasklist", "/FO", "CSV", "/NH"]).decode(errors="replace")
    for task in csv.reader(tasks.splitlines()):
        if not task:
            continue
        name = task[0].lower()
        if name in {"ff7rebirth.exe", "ff7rebirth_.exe", "qrenderdoc.exe"} or name.endswith("_test.exe"):
            raise SystemExit(f"Close {task[0]} before offline GPU tests")


# Two minutes each, most of it one processor thread (GPU validation's patching of our shaders, the reference light), where
# the others take 1 to 20 s: these start first.
LONG = ("*.ambient", "*.player", "*.own_rays", "*.stale", "*.cuts", "*.gi", "*.pt_reference", "*.probes_rr")


def longest_first(names):
    return sorted(names, key=lambda name: not any(fnmatch.fnmatchcase(name, p) for p in LONG))


def run(log, name, params):
    start = time.monotonic()
    with (log / f"{name}.txt").open("w", encoding="utf-8") as output:
        print(subprocess.list2cmdline(params), file=output, flush=True)
        try:
            status = subprocess.run(params, cwd=ROOT, stdout=output, stderr=subprocess.STDOUT, timeout=1200).returncode
        except (OSError, subprocess.TimeoutExpired) as error:
            print(error, file=output)
            status = 2
    elapsed = round(time.monotonic() - start, 1)
    print(f"{name} {f'FAILED ({status})' if status else 'PASS'} {elapsed}s", flush=True)
    return {"rc": status, "seconds": elapsed}


# These newer recordings exercise the same paths, not the historical frames.
# None means there is no calibrated replacement in this capture set.
ARCHIVE_REPLAYS = {
    "probes": "street.probes",
    "probes_rr": "street.probes_rr",
    "pt_reference": "street.pt_reference",
    "pt_lamps": None,
    "composite": "kalm.ambient",
    "manager": "kalm.manager",
    "sun": "street.sun_shadow",
    "local_shadow": "kalm.local_shadow",
    "direct_light": "ship.direct_hlsl",
    "local_shadow_f7739": "ship.local_shadow",
    "ao": "kalm.ao",
    "albedo": "kalm.albedo",
    "shadow_group": "kalm.shadow_group",
    "masked_scene": "street.masked_scene",
    "masked_scene_lists": "street.masked_split",
    "keep": None,
    "flat_group": "street.flat",
    "rt": "kalm.stream",
    "draws": "kalm.draws",
    "survey": "kalm.survey",
    "masks": "kalm-g3043.masks",
    "cut": "kalm.stream",
    "cut_flat": "ship.cut",
    "decode": "kalm.stream",
    "sss_guide": "kalm.sss_guide",
    "view_layout": "view_layout",
    "pass": "pass",
    "direct_light_hlsl": "ship.direct_hlsl",
}


def archive_commands(root, log, commands):
    extra = dict(
        [
            scene_test(root, log, "street", "probes", "probes"),
            scene_test(
                root,
                log,
                "street",
                "sun_shadow",
                "sun_shadow",
                "--compare-only",
                "--shadow-draws",
                root / "street-shadow-draws",
            ),
            scene_test(root, log, "ship", "local_shadow", "local_shadow", "--compare-only"),
        ]
    )
    available = commands | extra
    return {key: available[key] for key in ARCHIVE_REPLAYS.values() if key is not None}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", type=Path)
    parser.add_argument("--log", type=Path, default=BUILD / "capture_set")
    parser.add_argument("--archive-replays", action="store_true", help="run newer counterparts of archived tests")
    parser.add_argument("--probe-diagnostics", action="store_true", help="compare probe convergence on two scenes")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--only", nargs="+", help="case names or wildcards, e.g. 'street.*'")
    parser.add_argument("-j", "--jobs", type=int, default=4, help="cases at once (timings always run alone)")
    diagnostics = parser.add_mutually_exclusive_group()
    diagnostics.add_argument("--player-profile", action="store_true", help="only player timings, without GBV")
    diagnostics.add_argument("--player-noise", action="store_true", help="only player variance, with GBV")
    parser.add_argument("--direct-only", action="store_true", help="of either, the direct light's alone")
    add_cut_options(parser, diagnostics)
    args = parser.parse_args()
    check_cut_options(parser, args)
    if args.jobs < 1:
        parser.error("--jobs needs a positive count")
    if args.player_profile and os.environ.get("FF7RT_REQUIRE_GBV") == "1":
        parser.error("Player timings require a separate run without GPU validation")
    root = args.captures.resolve()
    cpu = dict(cpu_checks(root))
    gpu = dict(gpu_checks(root)) | dict(scene_checks(root, args.log.resolve()))
    commands = cpu | gpu
    if args.probe_diagnostics:
        if args.archive_replays or args.cut_option or args.player_profile or args.player_noise or args.direct_only:
            parser.error("--probe-diagnostics requires a separate validation run")
        commands = dict(
            [
                scene_test(root, args.log.resolve(), "street", "probes", "probes"),
                scene_test(root, args.log.resolve(), "street", "probes_fp32", "probes", "--fixed-fp32"),
                scene_test(root, args.log.resolve(), "street", "probes_long", "probes", "--long-warmup"),
                scene_test(root, args.log.resolve(), "kalm", "probes", "probes"),
            ]
        )
        gpu.update(commands)
    if args.archive_replays:
        if args.cut_option or args.player_profile or args.player_noise or args.direct_only:
            parser.error("--archive-replays requires a separate validation run")
        commands = archive_commands(root, args.log.resolve(), commands)
        print("No counterpart:", *(k for k, v in ARCHIVE_REPLAYS.items() if v is None))
    if args.cut_option:
        moving = args.cut_option == "--moving-cuts"
        key, cmd = scene_test(
            root,
            args.log.resolve(),
            "face" if moving else "kalm",
            "cuts",
            "player",
            args.cut_option,
            str(args.cut_count),
            "--cut-seed",
            str(args.cut_seed),
        )
        if moving:
            cmd.extend(["--environment", root / "kalm"])
            gpu[key] = cmd
        commands = {key: cmd}
    if args.player_profile or args.player_noise:
        # Keep exactly the geometry and materials of the corresponding validation run.
        commands = {k: v for k, v in gpu.items() if k.endswith(".player")}
        for cmd in commands.values():
            if args.player_profile:
                cmd.remove("--gbv")
                cmd.append("--player-profile")
            else:
                cmd.append("--player-noise")
            if args.direct_only:
                cmd.append("--direct-only")
    if args.only:
        selected = set()
        for pattern in args.only:
            matches = {k for k in commands if fnmatch.fnmatchcase(k, pattern)}
            if not matches:
                parser.error(f"Unknown case: {pattern}")
            selected.update(matches)
        commands = {k: v for k, v in commands.items() if k in selected}
    if args.list:
        print(*commands, sep="\n")
        return 0
    if not root.is_dir():
        parser.error(f"Capture directory missing: {root}")
    if args.archive_replays or commands.keys() & gpu.keys():
        check_gpu_idle()
        if not args.player_profile:
            os.environ["FF7RT_REQUIRE_GBV"] = "1"
    if args.log.is_dir() and any(args.log.iterdir()):
        parser.error("Choose an empty log folder for a new replay")
    args.log.mkdir(parents=True, exist_ok=True)
    results = {}
    with ThreadPoolExecutor(1 if args.player_profile else args.jobs) as pool:
        cases = {pool.submit(run, args.log, name, commands[name]): name for name in longest_first(commands)}
        for case in as_completed(cases):
            results[cases[case]] = case.result()
            ordered = {name: results[name] for name in commands if name in results}
            (args.log / "results.json").write_text(json.dumps(ordered, indent=2) + "\n", encoding="utf-8")
    failed = [k for k, v in results.items() if v["rc"]]
    print(f"{len(results) - len(failed)} / {len(results)} passed", flush=True)
    if args.archive_replays and not args.only:
        coverage = {
            case: {"replay": key, "rc": results[key]["rc"] if key else None} for case, key in ARCHIVE_REPLAYS.items()
        }
        (args.log / "archive.json").write_text(json.dumps(coverage, indent=2) + "\n", encoding="utf-8")
        print(
            sum(row["rc"] == 0 for row in coverage.values()),
            "of",
            len(coverage),
            "archived paths covered by newer inputs",
        )
    if failed:
        print("Failed", *failed)
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
