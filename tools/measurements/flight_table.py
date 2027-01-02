"""Recheck the unfilmed Chapter 12 table from tools/time_arms.sh.

Use the shared analysis Python. Report the mean of the run rates in each mode, including the rate of the
slowest 1% computed separately per run. The interval is 3 to 146 seconds throughout. A mode name on
a folder is not evidence that the lighting actually ran. Check the log and the renderer counters too.
--check-rr verifies the recommended RR requests and runtime on the test card in every lighting run.
--against BASELINE checks the earlier runs separately and compares matching passes in order.
Use --passes 3 for a third complete pass after the original forward and reverse pair.
--archive checks all nine modes, three runs each, against a Lighting ZIP, trial.json and session.ini.
--working-copy allows a local revision with a '+' suffix only with that archive. It cannot check release docs.
"""

import argparse
import configparser
import csv
import hashlib
import json
import re
import sys
import zipfile
from dataclasses import dataclass, field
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
    "defaultq": "Ray tracing, GI off, reflections off, shadows Quality, AO Quality",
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


def check_profile(log, mode, *, working_copy=False):
    """Verify the control or the requested lighting mode. Only runs with the RT part report its build."""
    if re.search(r"\|\s*ERROR\s*\|", log) or "Ray Tracing: GPU crash report" in log:
        raise ValueError("errors in ReShade.log")
    if "Check image written:" in log or "Check picture check_" in log:
        raise ValueError("diagnostic images recorded during timing, clear DumpFolder")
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
    revision = r"[0-9a-f]{7,40}\+?" if working_copy else r"[0-9a-f]{7,40}"
    if len(builds) != 1 or not re.fullmatch(revision, banners[0][0]):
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


@dataclass
class Candidate:
    package: str
    binary: str
    local: bool = False
    graphics: str | None = None
    settings: dict[str, str] = field(default_factory=dict)

    @classmethod
    def from_zip(cls, path, local=False):
        with zipfile.ZipFile(path) as archive:
            name = "FF7RebirthMods.addon64"
            if archive.namelist().count(name) != 1 or "FF7RebirthMods/INSTALL.txt" not in archive.namelist():
                raise ValueError("expected a lighting ZIP with one add-on and its guide")
            binary = hashlib.sha256(archive.read(name)).hexdigest()
        return cls(hashlib.sha256(path.read_bytes()).hexdigest(), binary, local)

    def verify(self, folder, mode, console):
        trial = json.loads((folder / "trial.json").read_text(encoding="utf-8"))
        if trial["package"] != self.package or trial["binary"] != self.binary:
            raise ValueError("archive or add-on digest changed")
        if trial["restored"] is not True or trial["code"] != 0 or "Restored installed add-on" not in console:
            raise ValueError("incomplete restoration")
        if trial["mode"] != command_mode(mode):
            raise ValueError("trial mode mismatch")
        profile = trial["profile"]
        if not re.fullmatch(r"[a-f0-9]{64}", profile) or f"temporary graphics profile {profile[:16]}" not in console:
            raise ValueError("missing graphics profile")
        if self.graphics is not None and profile != self.graphics:
            raise ValueError("graphics profile changed")
        self.graphics = profile
        data = (folder / "session.ini").read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        if digest != self.settings.setdefault(mode, digest):
            raise ValueError("settings changed between repeats")
        ini = configparser.ConfigParser(interpolation=None)
        ini.read_string(data.decode("utf-8-sig"))
        if ini.getint("FrameLimit", "Limit") != 237 or ini.getint("FrameLimit", "DynamicFG") != 0:
            raise ValueError("expected 237 FPS ceiling and game-controlled frame generation")
        for part in compare_film.PARTS:
            if ini.getint(part, "Load") != int(mode != "base" or part == "FrameLimit"):
                raise ValueError(f"unexpected Load for {part}")
        if ini.getint("NpcMotion", "SuperResolutionPreset") != (0 if mode == "same" else -1):
            raise ValueError("wrong Super Resolution request")
        if ini.get("FF7RebirthRayTracing", "DumpFolder", fallback="").strip():
            raise ValueError("diagnostic recording enabled")


def command_mode(mode):
    return {
        "base": "uncapped",
        "same": "game",
        "defaultq": "default-quality",
        "rtq": "rt-quality",
        "ptq": "pt-quality",
    }.get(mode, mode)


def check_session_log(text, mode, name):
    # PresentMon can insert UTF-16 warnings into the otherwise plain console transcript.
    expected = command_mode(mode)
    save = re.search(r"(?<!\S)ch12_bronco_start\.sav (?:in as|staged as|using existing) \S+", text)
    if not save or not re.search(rf"(?<!\S){re.escape(expected)} flight\s*$", text, re.MULTILINE):
        raise ValueError("wrong save or flight mode")
    if not re.search(rf"^{re.escape(name)}: done in \d+ s\s*$", text, re.MULTILINE):
        raise ValueError("session did not finish and restore")


def read_run(folder, mode, *, verify_rr=False, candidate=None):
    console = folder.with_suffix(".txt").read_bytes().replace(b"\0", b"").decode("utf-8", "replace")
    check_session_log(console, mode, folder.name)
    if candidate is not None:
        candidate.verify(folder, mode, console)
    if mode == "same":
        if candidate is None:
            raise ValueError("matching SR hints require an archived settings file")
        mode = "game"
    with (folder / "film.csv").open(encoding="utf-8") as f:
        if not f.readline().startswith("# unfilmed,"):
            raise ValueError("expected an unfilmed run")
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    build = check_profile(log, mode, working_copy=candidate is not None and candidate.local)
    if verify_rr and mode not in ("base", "game"):
        check_rr_setup(log)
    first, ms, gpu, _ = compare_film.checked_times(folder, (3, 146))
    mean, low = compare_film.rates(ms)
    return build, first, (mean, low, gpu.mean())


# One name per mode across the lighting's setup guide, its draft release notes and its status.
LABELS = {
    "base": "Frame Limit alone (237 FPS cap)",
    "game": "Mod on, lighting off (F2)",
    "same": "Lighting off, game SR hints",
    "default": "Shadows and AO",
    "defaultq": "Shadows and AO, Quality",
    "pt": "Path tracing, Performance (default)",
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


def packaged_rates(measured, packaged, rates, source):
    """An updated guide may accompany an otherwise identical tested package."""
    guide = "FF7RebirthMods/INSTALL.txt"

    def contents(path):
        with zipfile.ZipFile(path) as z:
            files = z.namelist()
            if len({name.casefold() for name in files}) != len(files) or files.count(guide) != 1:
                raise ValueError(f"{path} has duplicate entries or no guide")
            return {name: hashlib.sha256(z.read(name)).digest() for name in files if name != guide}, z.read(guide)

    tested, _ = contents(measured)
    payload, raw = contents(packaged)
    if tested != payload:
        raise ValueError("The measured and documented packages differ outside INSTALL.txt")
    if raw != source.read_bytes():
        raise ValueError("The packaged guide differs from the source")
    text = raw.decode("utf-8-sig").replace("\r\n", "\n").rstrip()
    check_rates(guide, text, rates)
    notes = packaged.with_suffix(".md").read_text(encoding="utf-8-sig")
    digest = hashlib.sha256(packaged.read_bytes()).hexdigest()
    binary = payload["FF7RebirthMods.addon64"].hex()
    if f"~~~text\n{text}\n~~~" not in notes or any(value not in notes.lower() for value in (digest, binary)):
        raise ValueError("The companion notes must include the measured add-on digest, ZIP digest and guide")
    return digest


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
    runs: dict[str, np.ndarray]
    order: list[list[str]]
    starts: set[int]


def measure(root, verify_rr=False, *, passes=2, shadows_quality=False, candidate=None):
    if passes < 2:
        raise ValueError("need at least the forward and reverse passes")
    starts, builds, runs = set(), set(), {}
    by_pass = [[] for _ in range(passes)]
    for mode in (*PROFILES, "same") if candidate else PROFILES:
        if mode == "defaultq" and not shadows_quality:
            continue
        samples = []
        for index in range(passes):
            suffix = f"_{index + 1}" if index else ""
            folder = root / (mode + suffix)
            try:
                build, first, stats = read_run(folder, mode, verify_rr=verify_rr, candidate=candidate)
                if first in starts:
                    raise ValueError("duplicate run clock")
                starts.add(first)
                by_pass[index].append((first, mode))
                if build:
                    builds.add(build)
                if len(builds) > 1:
                    raise ValueError("different builds in one comparison")
            except (OSError, ValueError, KeyError, IndexError, TypeError, csv.Error, configparser.Error) as error:
                raise ValueError(f"{folder.name}: {error}") from error
            samples.append(stats)
        runs[mode] = np.array(samples)
    order = [[mode for _, mode in sorted(group)] for group in by_pass]
    if max(by_pass[0]) >= min(by_pass[1]) or order[0] != order[1][::-1]:
        raise ValueError("expected a complete first pass and a second in reverse order")
    for index in range(2, passes):
        if max(by_pass[index - 1]) >= min(by_pass[index]):
            raise ValueError(f"pass {index + 1} started before pass {index} finished")
    return Flights(next(iter(builds)), runs, order, starts)


def pass_numbers(flights):
    return " / ".join(str(i + 1) for i in range(len(flights.order)))


def differences(new, old):
    """Pair first pass with first pass before averaging. Keep individual changes visible."""
    if old.starts & new.starts:
        raise ValueError("the two tables share a run clock")
    if new.order != old.order:
        raise ValueError("different flight order between tables")
    rows = [
        f"Change from {old.build} to {new.build}, in FPS except for GPU time",
        "",
        f"| Mode | Change {pass_numbers(new)} | Mean change | Slowest 1% change | GPU busy ms change |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for mode in new.runs:
        delta = new.runs[mode] - old.runs[mode]
        fps, low, gpu = delta.mean(axis=0)
        changes = " / ".join(f"{value:+z.2f}" for value in delta[:, 0])
        rows.append(f"| {mode} | {changes} | {fps:+z.2f} | {low:+z.2f} | {gpu:+z.2f} |")
    return "\n".join(rows)


def table(
    root,
    verify_docs=False,
    *,
    verify_rr=False,
    against=None,
    passes=2,
    shadows_quality=False,
    archive=None,
    working_copy=False,
    packaged_guide=None,
):
    if packaged_guide is not None and archive is None:
        raise ValueError("packaged guide requires an archive")
    if working_copy and (archive is None or verify_docs):
        raise ValueError("working copy requires an archive and cannot verify release docs")
    candidate = None
    if archive is not None:
        if against is not None:
            raise ValueError("verify candidate archives separately")
        candidate = Candidate.from_zip(archive, working_copy)
        verify_rr, shadows_quality, passes = True, True, max(passes, 3)
    results = measure(root, verify_rr, passes=passes, shadows_quality=shadows_quality, candidate=candidate)
    numbers = pass_numbers(results)
    rows = [f"Lighting build {results.build}, 143 seconds per run"]
    if candidate:
        if working_copy:
            rows.append("Local measurements only")
        rows.extend(
            [
                f"ZIP SHA-256 {candidate.package}",
                f"Add-on SHA-256 {candidate.binary}",
                f"Graphics SHA-256 {candidate.graphics}",
            ]
        )
    if verify_rr:
        rows.append(f"RR on both views, Auto requested F, SDK {RR_RELEASE}, loaded runtime {RR_RELEASE}.0")
    rows.extend(
        [
            "",
            f"| Mode | FPS {numbers} | Mean FPS | Slowest 1% {numbers} | Mean slowest 1% | GPU busy ms |",
            "| --- | ---: | ---: | ---: | ---: | ---: |",
        ]
    )
    rates = {}
    for mode, samples in results.runs.items():
        fps, low, gpu = samples.mean(axis=0)
        rates[mode] = fps, low
        averages = " / ".join(f"{value:.1f}" for value in samples[:, 0])
        lows = " / ".join(f"{value:.1f}" for value in samples[:, 1])
        rows.append(f"| {mode} | {averages} | {fps:.1f} | {lows} | {low:.1f} | {gpu:.2f} |")
    if archive is not None and (verify_docs or packaged_guide is not None):
        source = Path(__file__).resolve().parents[2] / "RayTracing/docs/setup.txt"
        digest = packaged_rates(archive, packaged_guide or archive, rates, source)
        rows.append(f"\nChecked guide and companion notes for ZIP SHA-256 {digest}")
    elif verify_docs:
        check_docs(results.build, rates)
    if against is not None:
        baseline = measure(against, verify_rr, passes=passes, shadows_quality=shadows_quality)
        rows.extend(["", differences(results, baseline)])
    return "\n".join(rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--check-docs", action="store_true", help="Check the measured guide and notes")
    parser.add_argument("--packaged-guide", type=Path, help="Check a ZIP with only the guide updated and matching notes")
    parser.add_argument(
        "--check-rr", action="store_true", help="Check Auto, preset F and the loaded RR runtime on every pass"
    )
    parser.add_argument("--passes", type=int, default=2, help="Number of complete passes, including the reverse pass")
    parser.add_argument("--shadows-quality", action="store_true", help="Also require defaultq in every pass")
    parser.add_argument("--archive", type=Path, help="Verify the full nine-mode schedule against the tested ZIP")
    parser.add_argument("--working-copy", action="store_true", help="Accept a local revision with a tested archive")
    parser.add_argument("--against", type=Path, metavar="BASELINE", help="Show changes from another complete table")
    args = parser.parse_args()
    try:
        print(
            table(
                args.folder,
                args.check_docs,
                verify_rr=args.check_rr,
                against=args.against,
                passes=args.passes,
                shadows_quality=args.shadows_quality,
                archive=args.archive,
                working_copy=args.working_copy,
                packaged_guide=args.packaged_guide,
            )
        )
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        sys.exit(f"No table. {error}")
