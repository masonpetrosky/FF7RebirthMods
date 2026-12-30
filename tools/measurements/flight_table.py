"""Recheck both passes of the unfilmed Chapter 12 table from tools/time_arms.sh.

Use the shared analysis Python. Report the mean of each pair of run rates, including the rate of the
slowest 1% computed separately per run. The interval is 3 to 146 seconds throughout. A mode name on
a folder is not evidence that the lighting actually ran. Check the log and the renderer counters too.
--check-rr verifies the recommended RR requests and runtime on the test card in every lighting run.
--against BASELINE checks the earlier fourteen runs separately and compares the two passes in order.
"""

import argparse
import csv
import re
import sys
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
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


# These are the versions and feature requests for the performance table on the test card.
# Other configurations, including the game's original library, can still run the mod.
RR_RELEASE = "310.9.16"


def check_rr_setup(log):
    """Require evidence from feature creation and the library actually loaded. A request isn't a driver decision."""
    primary = secondary = libraries = 0
    for line in re.findall(r"Ray Reconstruction: ([^\r\n]+)", log):
        if line.startswith("running from "):
            modules = line.removeprefix("running from ").split("; ")
            for module in modules:
                name = re.split(r"[\\/]", module)[-1]
                if name.lower() != f"nvngx_dlssd.dll ({RR_RELEASE}.0)":
                    raise ValueError(f"expected the loaded RR runtime {RR_RELEASE}.0")
            libraries += 1
        elif line.startswith("no second feature"):
            raise ValueError("RR fell back to one view")
        elif line.startswith(("feature for ", "a second feature for ")):
            second = line.startswith("a second ")
            request = line.removeprefix("a second ")
            if not (
                request.startswith("feature for 1920x1080 -> 3840x2160, quality mode 0,")
                and f", preset F asked (Auto, SDK {RR_RELEASE} default)" in request
                and request.endswith(": created")
            ):
                raise ValueError("expected successful 4K Performance RR creation with Auto requesting F")
            if second:
                secondary += 1
            else:
                primary += 1
    if not primary or not secondary:
        raise ValueError("missing creation of one or both RR views")
    if primary != libraries:
        raise ValueError("missing or unmatched RR library report")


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


def read_run(folder, mode, *, verify_rr=False):
    console = folder.with_suffix(".txt").read_bytes().replace(b"\0", b"").decode("utf-8", "replace")
    check_session_log(console, mode, folder.name)
    with (folder / "film.csv").open(encoding="utf-8") as f:
        if not f.readline().startswith("# unfilmed,"):
            raise ValueError("expected an unfilmed run")
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    build = check_profile(log, mode)
    if verify_rr and mode not in ("base", "game"):
        check_rr_setup(log)
    first, ms, gpu, _ = compare_film.checked_times(folder, (3, 146))
    mean, low = compare_film.rates(ms)
    return build, first, (mean, low, gpu.mean())


# One name per mode across the lighting's setup guide, its draft release notes and its status.
LABELS = {
    "base": "Frame Limit alone (237 FPS cap)",
    "game": "Mod on, lighting off (F2)",
    "default": "Shadows and AO (default)",
    "pt": "Path tracing, Performance",
    "rt": "All four RT effects, Performance",
    "ptq": "Path tracing, Quality",
    "rtq": "All four RT effects, Quality",
}


def check_rates(name, text, rates):
    """Read either the fixed-width guide or a Markdown table, without trusting the order of its rows."""
    lines = [" ".join(line.replace("|", " ").split()) for line in text.splitlines()]
    for mode, (fps, low) in rates.items():
        label = LABELS[mode]
        found = [line for line in lines if line.startswith(label + " ")]
        expected = f"{label} {fps:.1f} {low:.1f}"
        if found != [expected]:
            raise ValueError(f"{name}: expected one row '{expected}', found {found}")


def check_docs(build, rates):
    repo = Path(__file__).resolve().parents[2]
    for name in ("RayTracing/docs/setup.txt", "RayTracing/docs/release-notes-draft.md", "RayTracing/docs/state.md"):
        text = (repo / name).read_text(encoding="utf-8")
        if name.endswith(".md") and not re.search(rf"\b{re.escape(build)}\b", text):
            raise ValueError(f"{name}: missing measured build {build}")
        check_rates(name, text, rates)


@dataclass
class Flights:
    build: str
    pairs: dict[str, np.ndarray]
    order: list[str]
    starts: set[int]


def measure(root, verify_rr=False):
    starts, builds, pairs = set(), set(), {}
    passes = ([], [])
    for mode in PROFILES:
        pair = []
        for index, suffix in enumerate(("", "_2")):
            folder = root / (mode + suffix)
            try:
                build, first, stats = read_run(folder, mode, verify_rr=verify_rr)
                if first in starts:
                    raise ValueError("duplicate run clock")
                starts.add(first)
                passes[index].append((first, mode))
                if build:
                    builds.add(build)
                if len(builds) > 1:
                    raise ValueError("different builds in one comparison")
            except (OSError, ValueError, KeyError, IndexError, TypeError, csv.Error) as error:
                raise ValueError(f"{folder.name}: {error}") from error
            pair.append(stats)
        pairs[mode] = np.array(pair)
    forward = [mode for _, mode in sorted(passes[0])]
    backward = [mode for _, mode in sorted(passes[1], reverse=True)]
    if max(passes[0]) >= min(passes[1]) or forward != backward:
        raise ValueError("expected a complete first pass and a second in reverse order")
    return Flights(next(iter(builds)), pairs, forward, starts)


def differences(new, old):
    """Pair first pass with first pass before averaging. Keep both changes visible."""
    if old.starts & new.starts:
        raise ValueError("the two tables share a run clock")
    if new.order != old.order:
        raise ValueError("different flight order between tables")
    rows = [
        f"Change from {old.build} to {new.build}, in FPS except for GPU time",
        "",
        "| Mode | Change 1 / 2 | Mean change | Slowest 1% change | GPU busy ms change |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for mode in PROFILES:
        delta = new.pairs[mode] - old.pairs[mode]
        fps, low, gpu = delta.mean(axis=0)
        rows.append(f"| {mode} | {delta[0, 0]:+z.2f} / {delta[1, 0]:+z.2f} | {fps:+z.2f} | {low:+z.2f} | {gpu:+z.2f} |")
    return "\n".join(rows)


def table(root, verify_docs=False, *, verify_rr=False, against=None):
    results = measure(root, verify_rr)
    rows = [f"Lighting build {results.build}, 143 seconds per run"]
    if verify_rr:
        rows.append(f"RR on both views, Auto requested F, SDK {RR_RELEASE}, loaded runtime {RR_RELEASE}.0")
    rows.extend(
        [
            "",
            "| Mode | FPS 1 / 2 | Mean FPS | Slowest 1% 1 / 2 | Mean slowest 1% | GPU busy ms |",
            "| --- | ---: | ---: | ---: | ---: | ---: |",
        ]
    )
    rates = {}
    for mode, pair in results.pairs.items():
        fps, low, gpu = pair.mean(axis=0)
        rates[mode] = fps, low
        a, b = pair
        rows.append(
            f"| {mode} | {a[0]:.1f} / {b[0]:.1f} | {fps:.1f} | {a[1]:.1f} / {b[1]:.1f} | {low:.1f} | {gpu:.2f} |"
        )
    if verify_docs:
        check_docs(results.build, rates)
    if against is not None:
        rows.extend(["", differences(results, measure(against, verify_rr))])
    return "\n".join(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--check-docs", action="store_true", help="Check the lighting's guide, draft notes and status")
    parser.add_argument(
        "--check-rr", action="store_true", help="Check Auto, preset F and the loaded RR runtime on both passes"
    )
    parser.add_argument("--against", type=Path, metavar="BASELINE", help="Show changes from another complete table")
    args = parser.parse_args()
    try:
        print(table(args.folder, args.check_docs, verify_rr=args.check_rr, against=args.against))
    except ValueError as error:
        sys.exit(f"No table. {error}")
