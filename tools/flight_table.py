"""Recheck both passes of the unfilmed Chapter 12 table from tools/time_arms.sh.

Use the shared analysis Python. Report the mean of each pair of run rates, including the rate of the
slowest 1% computed separately per run. The interval is 3 to 146 seconds throughout. A mode name on
a folder is not evidence that the lighting actually ran. Check the log and the renderer counters too.
"""

import argparse
import csv
import re
import sys
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import check_lighting_session
import compare_film
import numpy as np

PROFILES = {
    "base": None,
    "game": "game lighting",
    "default": "Ray tracing, GI off, reflections off, shadows Performance, AO Performance",
    "pt": "Path tracing, Performance",
    "rt": "Ray tracing, GI Performance, reflections Performance, shadows Performance, AO Performance",
    "ptq": "Path tracing, Quality",
    "rtq": "Ray tracing, GI Quality, reflections Quality, shadows Quality, AO Quality",
}
OFF = {
    "Anisotropic Filtering",
    "NPC Motion",
    "Ray Tracing and Path Tracing",
    "Streaming Fix",
    "Vegetation and Hair Fix",
}


def check_profile(log, mode):
    """Verify the control or the requested lighting mode. Only runs with the RT part report its build."""
    if re.search(r"\|\s*ERROR\s*\|", log) or "Ray Tracing: GPU crash report" in log:
        raise ValueError("errors in ReShade.log")
    if "reads the add-on's limit" not in log or "Width = 3840, Height = 2160" not in log:
        raise ValueError("missing Frame Limit or 4K swap chain")
    disabled = set(re.findall(r"\[FF7 Rebirth Mods\] ([^\r\n]+) is off \(Load=0 in its section\)", log))
    banners = re.findall(r"Ray Tracing: Loaded, built from commit ([^;]+); ([^\r\n]+)", log)
    if mode == "base":
        if disabled != OFF or banners:
            raise ValueError("expected only Frame Limit")
        return None
    if disabled or not banners or any(f"; {PROFILES[mode]}," not in line for _, line in banners):
        raise ValueError(f"expected all parts with {PROFILES[mode]}")
    builds = {build for build, _ in banners}
    if len(builds) != 1 or not re.fullmatch(r"[0-9a-f]{7,40}", banners[0][0]):
        raise ValueError("expected a single clean build")
    if set(re.findall(r"slDLSSGSetOptions frame=\d+ .*?mode=(\d+)", log)) != {"0"}:
        raise ValueError("expected frame generation off")
    if mode == "game":
        # RR starts enabled until the lighting component publishes its state on the first Present.
        _, off, after = log.partition("Ray Reconstruction off:")
        if not off or "Ray Reconstruction on." in after or check_lighting_session.START in log:
            raise ValueError("expected Super Resolution with lighting off")
    else:
        if "Ray Reconstruction: feature for 1920x1080 -> 3840x2160, quality mode 0" not in log:
            raise ValueError("expected 4K DLSS Performance")
        check_lighting_session.check_session(log, flight=True, mode=mode.removesuffix("q"), quality=mode.endswith("q"))
    return banners[0][0]


def check_session_log(text, mode, name):
    # PresentMon can insert UTF-16 warnings into the otherwise plain console transcript.
    expected = {"base": "uncapped", "rtq": "rt-quality", "ptq": "pt-quality"}.get(mode, mode)
    if "ch12_bronco_start.sav in as " not in text or f" {expected} flight" not in text:
        raise ValueError("wrong save or flight mode")
    if not re.search(rf"^{re.escape(name)}: done in \d+ s\s*$", text, re.MULTILINE):
        raise ValueError("session did not finish and restore")


def read_run(folder, mode):
    console = folder.with_suffix(".txt").read_bytes().replace(b"\0", b"").decode("utf-8", "replace")
    check_session_log(console, mode, folder.name)
    with (folder / "film.csv").open(encoding="utf-8") as f:
        if not f.readline().startswith("# unfilmed,"):
            raise ValueError("expected an unfilmed run")
    build = check_profile((folder / "ReShade.log").read_text(encoding="utf-8"), mode)
    first, ms, gpu, _ = compare_film.checked_times(folder, (3, 146))
    mean, low = compare_film.rates(ms)
    return build, first, (mean, low, gpu.mean())


def table(root):
    starts, builds, rows = set(), set(), []
    for mode in PROFILES:
        pair = []
        for suffix in ("", "_2"):
            folder = root / (mode + suffix)
            try:
                build, first, stats = read_run(folder, mode)
                if first in starts:
                    raise ValueError("duplicate run clock")
                starts.add(first)
                if build:
                    builds.add(build)
                if len(builds) > 1:
                    raise ValueError("different builds in one comparison")
            except (OSError, ValueError, KeyError, IndexError, TypeError, csv.Error) as error:
                raise ValueError(f"{folder.name}: {error}") from error
            pair.append(stats)
        fps, low, gpu = np.mean(pair, axis=0)
        a, b = pair
        rows.append(
            f"| {mode} | {a[0]:.1f} / {b[0]:.1f} | {fps:.1f} | {a[1]:.1f} / {b[1]:.1f} | {low:.1f} | {gpu:.2f} |"
        )
    return "\n".join(
        [
            f"Lighting build {next(iter(builds))}, 143 seconds per run",
            "",
            "| Mode | FPS 1 / 2 | Mean FPS | Slowest 1% 1 / 2 | Mean slowest 1% | GPU busy ms |",
            "| --- | ---: | ---: | ---: | ---: | ---: |",
            *rows,
        ]
    )


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    try:
        print(table(parser.parse_args().folder))
    except ValueError as error:
        sys.exit(f"No table. {error}")
