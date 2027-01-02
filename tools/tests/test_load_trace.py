"""Automated contract tests for Combined and standalone add-ons via build/load_trace.exe.

Exercises load/unload lifecycle without requiring a GPU or the game installation:
  1. Combined fresh load & unload with every part enabled (exports, single overlay, every INI section read), the
     release without the lighting and the build with it: the release never looks at the lighting's section.
  2. Load=0 suppression (disabled parts register nothing and read no settings beyond Load).
  3. ImportedOldInis migration on first start + idempotency (zero INI writes) on second start.
  4. Standalone coexistence guard (Combined yields a part when its standalone .addon64 is beside it).
  5. Standalone add-ons load and unload cleanly with NAME/DESCRIPTION exports.

Usage:
  python tools/tests/test_load_trace.py [--build-dir build]
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]

STANDALONES: list[tuple[str, str]] = [
    ("Anisotropic", "FF7RebirthAnisotropic.addon64"),
    ("FrameLimit", "FF7RebirthFrameLimit.addon64"),
    ("NpcMotion", "FF7RebirthNpcMotion.addon64"),
    ("RayTracing", "FF7RebirthRayTracing.addon64"),
    ("StreamingFix", "FF7RebirthStreamingFix.addon64"),
    ("VegetationAndHairFix", "FF7RebirthVegetationAndHairFix.addon64"),
]


TARGETS = ["load_trace", "FF7RebirthMods", "FF7RebirthModsLighting", *(Path(f).stem for _, f in STANDALONES)]


def require_current(build_dir: Path) -> None:
    """Ask the same Ninja that built the add-ons about dirty transitive dependencies."""
    cache = (build_dir / "CMakeCache.txt").read_text(encoding="utf-8")
    ninja = next((line.partition("=")[2] for line in cache.splitlines() if line.startswith("CMAKE_MAKE_PROGRAM:")), "")
    if Path(ninja).stem.lower() != "ninja":
        raise RuntimeError("Expected a Ninja build. Run tools/check_fast.ps1 -Build.")
    plan = subprocess.run(
        [ninja, "-n", "-d", "explain", *TARGETS], cwd=build_dir, capture_output=True, text=True, check=True
    )
    # The always-run commit stamp makes Ninja predict relinks even when build_info.h
    # won't change. Ignore that propagation only. A stale input has its own reason.
    stamp = {
        "output RayTracing/CMakeFiles/build_info doesn't exist",
        "RayTracing/build_info.h is dirty",
        *(
            f"RayTracing/CMakeFiles/RayTracingPart.dir/src/addon/{unit}.cpp.obj is dirty"
            for unit in ("addon", "addon_diagnostics", "addon_settings")
        ),
    }
    reasons = {line.removeprefix("ninja explain: ").replace("\\", "/") for line in plan.stderr.splitlines()}
    if reasons - stamp or (not reasons and plan.stdout.strip() != "ninja: no work to do."):
        raise RuntimeError(f"Rebuild stale targets with tools/check_fast.ps1 -Build.\n{plan.stderr}{plan.stdout}")


def run_trace(load_trace: Path, trace_file: Path, addons: list[Path]) -> list[str]:
    cmd = [str(load_trace), str(trace_file), *[str(a) for a in addons]]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=60, check=False)
    if res.returncode != 0:
        raise AssertionError(f"load_trace failed (rc={res.returncode})\nstdout:\n{res.stdout}\nstderr:\n{res.stderr}")
    if not trace_file.exists():
        raise AssertionError(f"load_trace did not create trace file {trace_file}")
    lines = trace_file.read_text(encoding="utf-8", errors="replace").splitlines()
    if "loader: done" not in lines:
        raise AssertionError("trace did not reach 'loader: done' (crash or hang on unload)")
    return lines


def stage_dxc(stage_dir: Path, folder_name: str) -> None:
    dxc = ROOT / "third_party" / "dxc" / "release" / "bin" / "x64" / "dxcompiler.dll"
    if dxc.exists():
        target_dir = stage_dir / folder_name
        target_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(dxc, target_dir / "dxcompiler.dll")


def assert_contains(lines: list[str], needle: str, label: str) -> None:
    if not any(needle in line for line in lines):
        sample = "\n".join(lines[:40])
        raise AssertionError(f"[{label}] expected substring {needle!r} not found in trace:\n{sample}")


def assert_not_contains(lines: list[str], needle: str, label: str) -> None:
    hits = [line for line in lines if needle in line]
    if hits:
        raise AssertionError(f"[{label}] unexpected substring {needle!r} found:\n" + "\n".join(hits[:10]))


def test_lighting_archive(load_trace: Path, archive: Path, tested: Path) -> None:
    """Exercise the default, upgrade and rollback profiles with the actual six-part ZIP."""
    with tempfile.TemporaryDirectory(prefix="ff7r_lt_zip_") as td, zipfile.ZipFile(archive) as package:
        tmp = Path(td)
        addon = tmp / "FF7RebirthMods.addon64"
        ini = tmp / "FF7RebirthMods.ini"
        for file in (addon.name, ini.name, "FF7RebirthMods/dxcompiler.dll"):
            if package.namelist().count(file) != 1:
                raise AssertionError(f"missing or duplicate package member {file}")
            package.extract(file, tmp)
        if addon.read_bytes() != tested.read_bytes():
            raise AssertionError("archived lighting add-on differs from the tested build")
        supplied = ini.read_bytes()
        old = {
            "FF7RebirthFrameLimit.ini": b"[FrameLimit]\r\nLimit=90\r\nDynamicFG=1\r\n",
            "FF7RebirthRayTracing.ini": b"[FF7RebirthRayTracing]\r\nLoad=0\r\nLightingMode=1\r\n",
        }

        def launch(label: str, mode: int, quality: int, auto: int, weight: int) -> None:
            before = ini.read_bytes()
            for n in (1, 2):
                lines = run_trace(load_trace, tmp / f"{label}-{n}.txt", [addon])
                assert_contains(lines, "unregister_addon FF7RebirthMods.addon64", label)
                assert_not_contains(lines, "ini write ", label)
                for section, key, fallback, expected in (
                    ("FrameLimit", "DynamicFG", 0, auto),
                    ("FrameLimit", "GeneratedFrameWeight", 25, weight),
                    ("FF7RebirthRayTracing", "LightingMode", 2, mode),
                    ("FF7RebirthRayTracing", "PathQuality", 0, quality),
                    ("FF7RebirthRayTracing", "SunShadows", 1, 1),
                    ("FF7RebirthRayTracing", "LocalShadows", 1, 1),
                    ("FF7RebirthRayTracing", "RtAo", 1, 1),
                    ("FF7RebirthRayTracing", "RtGi", 0, 0),
                    ("FF7RebirthRayTracing", "RtReflections", 0, 0),
                ):
                    assert_contains(lines, f"ini int [{section}] {key} (fallback {fallback}) = {expected} in ", label)
                if ini.read_bytes() != before:
                    raise AssertionError(f"{label} changed the player's profile on load")

        launch("clean", 2, 0, 0, 25)
        for name, data in old.items():
            (tmp / name).write_bytes(data)
        launch("standalone-leftovers", 2, 0, 0, 25)
        ini.write_bytes(
            b"[FF7RebirthMods]\r\nImportedOldInis=1\r\n"
            b"[FrameLimit]\r\nDynamicFG=2\r\nGeneratedFrameWeight=40\r\n"
            b"[FF7RebirthRayTracing]\r\nLightingMode=1\r\nPathQuality=1\r\n"
        )
        launch("private-preview", 1, 1, 2, 40)
        ini.write_bytes(supplied)
        launch("reset", 2, 0, 0, 25)
        for name, data in old.items():
            if (tmp / name).read_bytes() != data:
                raise AssertionError(f"modified old settings in {name}")


def test_combined_all_enabled(load_trace: Path, combined_src: Path, lighting: bool) -> None:
    with tempfile.TemporaryDirectory(prefix="ff7r_lt_all_") as td:
        tmp = Path(td)
        addon = tmp / "FF7RebirthMods.addon64"
        shutil.copy2(combined_src, addon)
        stage_dxc(tmp, "FF7RebirthMods")
        (tmp / "FF7RebirthMods.ini").write_text(
            "[FF7RebirthMods]\r\nImportedOldInis=1\r\n"
            "[Anisotropic]\r\nLoad=1\r\n"
            "[FrameLimit]\r\nLoad=1\r\n"
            "[NpcMotion]\r\nLoad=1\r\n"
            "[FF7RebirthRayTracing]\r\nLoad=1\r\n"
            "[StreamingFix]\r\nLoad=1\r\n"
            "[VegetationAndHairFix]\r\nLoad=1\r\n",
            encoding="ascii",
        )
        lines = run_trace(load_trace, tmp / "trace.txt", [addon])
        assert_contains(lines, 'loader: NAME "FF7 Rebirth Mods"', "combined_all")
        assert_contains(lines, "register_addon FF7RebirthMods.addon64", "combined_all")
        assert_contains(lines, "unregister_addon FF7RebirthMods.addon64", "combined_all")
        reg_overlays = [line for line in lines if line.startswith("register_overlay ")]
        unreg_overlays = [line for line in lines if line.startswith("unregister_overlay ")]
        if len(reg_overlays) != 1 or len(unreg_overlays) != 1:
            raise AssertionError(
                f"[combined_all] expected 1 overlay register/unregister, got {reg_overlays} / {unreg_overlays}"
            )
        for section in (
            "[Anisotropic]",
            "[FrameLimit]",
            "[NpcMotion]",
            "[StreamingFix]",
            "[VegetationAndHairFix]",
        ):
            assert_contains(lines, f"ini int {section}", "combined_all")
        (assert_contains if lighting else assert_not_contains)(lines, "[FF7RebirthRayTracing]", "combined_all")
        # Existing INIs without the new keys keep game-controlled FG until the player opts in.
        for key, default in (("DynamicFG", 0), ("GeneratedFrameWeight", 25), ("DynamicVSync", 0)):
            assert_contains(lines, f"ini int [FrameLimit] {key} (fallback {default}) = {default} in ", "combined_all")
        assert_not_contains(lines, "ini write ", "combined_all")


def test_combined_load_zero(load_trace: Path, combined_src: Path, lighting: bool) -> None:
    with tempfile.TemporaryDirectory(prefix="ff7r_lt_off_") as td:
        tmp = Path(td)
        addon = tmp / "FF7RebirthMods.addon64"
        shutil.copy2(combined_src, addon)
        stage_dxc(tmp, "FF7RebirthMods")
        (tmp / "FF7RebirthMods.ini").write_text(
            "[FF7RebirthMods]\r\nImportedOldInis=1\r\n"
            "[Anisotropic]\r\nLoad=0\r\n"
            "[FrameLimit]\r\nLoad=1\r\n"
            "[NpcMotion]\r\nLoad=0\r\n"
            "[FF7RebirthRayTracing]\r\nLoad=0\r\n"
            "[StreamingFix]\r\nLoad=0\r\n"
            "[VegetationAndHairFix]\r\nLoad=1\r\n",
            encoding="ascii",
        )
        lines = run_trace(load_trace, tmp / "trace.txt", [addon])
        assert_contains(lines, "Anisotropic Filtering is off (Load=0 in its section).", "load_zero")
        assert_contains(lines, "NPC Motion is off (Load=0 in its section).", "load_zero")
        if lighting:
            assert_contains(lines, "Ray Tracing and Path Tracing is off (Load=0 in its section).", "load_zero")
        assert_not_contains(lines, "ini int [Anisotropic] MaxAnisotropy", "load_zero")
        assert_not_contains(lines, "ini int [NpcMotion] Enabled", "load_zero")
        assert_not_contains(lines, "ini int [FF7RebirthRayTracing] Capture", "load_zero")
        assert_contains(lines, "ini int [FrameLimit] Limit", "load_zero")


def test_combined_ini_migration(load_trace: Path, combined_src: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="ff7r_lt_mig_") as td:
        tmp = Path(td)
        addon = tmp / "FF7RebirthMods.addon64"
        shutil.copy2(combined_src, addon)
        stage_dxc(tmp, "FF7RebirthMods")
        (tmp / "FF7RebirthMods.ini").write_text(
            "[FF7RebirthMods]\r\n"
            "[Anisotropic]\r\nLoad=1\r\nMaxAnisotropy=16\r\n"
            "[FrameLimit]\r\nLoad=1\r\nLimit=60\r\n"
            "[NpcMotion]\r\nLoad=0\r\n"
            "[FF7RebirthRayTracing]\r\nLoad=0\r\n"
            "[StreamingFix]\r\nLoad=0\r\n"
            "[VegetationAndHairFix]\r\nLoad=0\r\n",
            encoding="ascii",
        )
        (tmp / "FF7RebirthAnisotropic.ini").write_text("[Anisotropic]\r\nMaxAnisotropy=8\r\n", encoding="ascii")
        (tmp / "FF7RebirthFrameLimit.ini").write_text("[FrameLimit]\r\nLimit=90\r\n", encoding="ascii")

        old = tmp / "FF7RebirthFrameLimit.ini"
        settings = old.read_bytes()
        destination = tmp / "FF7RebirthMods.ini"
        original = destination.read_bytes()
        for key in ("Limit", "Imported_Anisotropic", "ImportedOldInis"):
            destination.write_bytes(original)
            with patch.dict(os.environ, {"FF7R_TRACE_FAIL_KEY": key}):
                failed = run_trace(load_trace, tmp / f"{key}.txt", [addon])
            assert_contains(failed, "Settings migration incomplete", key)
            if key == "Limit":
                assert_not_contains(failed, "ini write [FF7RebirthMods] ImportedOldInis", key)
            assert b"ImportedOldInis" not in (tmp / "FF7RebirthMods.ini").read_bytes()
            edited = destination.read_bytes().replace(b"MaxAnisotropy=8", b"MaxAnisotropy=4")
            assert b"MaxAnisotropy=4" in edited
            destination.write_bytes(edited)
            retry = run_trace(load_trace, tmp / f"retry-{key}.txt", [addon])
            assert_not_contains(retry, "ini write [Anisotropic] MaxAnisotropy", key)
            assert_contains(retry, "ini int [Anisotropic] MaxAnisotropy (fallback 16) = 4", key)
        destination.write_bytes(original)
        old.write_bytes(b"[FrameLimit]\r\nLimit=" + b"9" * 3000 + b"\r\n")
        truncated = run_trace(load_trace, tmp / "truncated.txt", [addon])
        assert_not_contains(truncated, "ini write [FrameLimit] Limit", "truncated")
        assert_not_contains(truncated, "ini write [FF7RebirthMods] ImportedOldInis", "truncated")
        destination.write_bytes(original)
        old.write_bytes(settings)
        first = run_trace(load_trace, tmp / "trace1.txt", [addon])
        assert_contains(first, 'ini write [Anisotropic] MaxAnisotropy = "8"', "migration_first")
        assert_contains(first, 'ini write [FrameLimit] Limit = "90"', "migration_first")
        assert_contains(first, 'ini write [FF7RebirthMods] ImportedOldInis = "1"', "migration_first")
        assert_contains(first, "ini int [Anisotropic] MaxAnisotropy (fallback 16) = 8", "migration_first")
        assert_contains(first, "ini int [FrameLimit] Limit (fallback -1) = 90", "migration_first")

        second = run_trace(load_trace, tmp / "trace2.txt", [addon])
        assert_not_contains(second, "ini write ", "migration_second")
        assert_contains(second, "ini int [Anisotropic] MaxAnisotropy (fallback 16) = 8", "migration_second")
        assert_contains(second, "ini int [FrameLimit] Limit (fallback -1) = 90", "migration_second")


def test_standalone_coexistence(load_trace: Path, combined_src: Path, aniso_src: Path) -> None:
    with tempfile.TemporaryDirectory(prefix="ff7r_lt_coex_") as td:
        tmp = Path(td)
        combined = tmp / "FF7RebirthMods.addon64"
        aniso = tmp / "FF7RebirthAnisotropic.addon64"
        shutil.copy2(combined_src, combined)
        shutil.copy2(aniso_src, aniso)
        stage_dxc(tmp, "FF7RebirthMods")
        (tmp / "FF7RebirthMods.ini").write_text(
            "[FF7RebirthMods]\r\nImportedOldInis=1\r\n"
            "[Anisotropic]\r\nLoad=1\r\n"
            "[FrameLimit]\r\nLoad=0\r\n"
            "[NpcMotion]\r\nLoad=0\r\n"
            "[FF7RebirthRayTracing]\r\nLoad=0\r\n"
            "[StreamingFix]\r\nLoad=0\r\n"
            "[VegetationAndHairFix]\r\nLoad=0\r\n",
            encoding="ascii",
        )
        lines = run_trace(load_trace, tmp / "trace.txt", [aniso, combined])
        assert_contains(lines, "Anisotropic Filtering is left to FF7RebirthAnisotropic.addon64", "coexistence")
        assert_contains(lines, "unregister_addon FF7RebirthMods.addon64", "coexistence")
        assert_contains(lines, "unregister_addon FF7RebirthAnisotropic.addon64", "coexistence")


def test_standalones(load_trace: Path, build_dir: Path) -> int:
    checked = 0
    for mod, filename in STANDALONES:
        src = build_dir / mod / filename
        with tempfile.TemporaryDirectory(prefix=f"ff7r_lt_{mod.lower()}_") as td:
            tmp = Path(td)
            addon = tmp / filename
            shutil.copy2(src, addon)
            stage_dxc(tmp, Path(filename).stem)
            lines = run_trace(load_trace, tmp / "trace.txt", [addon])
            assert_contains(lines, f"register_addon {filename}", mod)
            assert_contains(lines, f"unregister_addon {filename}", mod)
            assert_not_contains(lines, "loader: NAME (none)", mod)
            assert_not_contains(lines, "loader: DESCRIPTION (none)", mod)
            checked += 1
    return checked


def main() -> int:
    parser = argparse.ArgumentParser(description="Automated load_trace contract tests")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "build", help="Root CMake build directory")
    parser.add_argument("--lighting-archive", type=Path, help="verify and load the packaged lighting ZIP")
    parser.add_argument("--targets", action="store_true", help="print required CMake targets and exit")
    args = parser.parse_args()
    if args.targets:
        print(*TARGETS, sep="\n")
        return 0

    build_dir = args.build_dir
    load_trace = build_dir / "load_trace.exe"
    combined = build_dir / "Combined" / "FF7RebirthMods.addon64"
    with_lighting = build_dir / "CombinedLighting" / "FF7RebirthMods.addon64"
    if args.lighting_archive:
        test_lighting_archive(load_trace, args.lighting_archive, with_lighting)
        print("[ok]   lighting_archive")
        return 0
    required = [load_trace, combined, with_lighting, *(build_dir / mod / name for mod, name in STANDALONES)]
    missing = [str(p) for p in required if not p.is_file()]
    if missing:
        print(f"Missing {', '.join(missing)}. Run tools/check_fast.ps1 -Build.", file=sys.stderr)
        return 2
    try:
        require_current(build_dir)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        return 2

    cases = [
        ("combined_all_enabled", lambda: test_combined_all_enabled(load_trace, combined, False)),
        ("combined_load_zero", lambda: test_combined_load_zero(load_trace, combined, False)),
        ("lighting_all_enabled", lambda: test_combined_all_enabled(load_trace, with_lighting, True)),
        ("lighting_load_zero", lambda: test_combined_load_zero(load_trace, with_lighting, True)),
        ("combined_ini_migration", lambda: test_combined_ini_migration(load_trace, combined)),
    ]
    aniso = build_dir / "Anisotropic" / dict(STANDALONES)["Anisotropic"]
    cases.append(("standalone_coexistence", lambda: test_standalone_coexistence(load_trace, combined, aniso)))

    for name, fn in cases:
        fn()
        print(f"[ok]   {name}")

    n_standalone = test_standalones(load_trace, build_dir)
    print(f"[ok]   standalones ({n_standalone} add-ons)")

    print("load_trace contract tests passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
