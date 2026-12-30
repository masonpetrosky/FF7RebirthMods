"""Chapter 11 forest, from compare_film record --unfilmed, LogSeconds=1 and frame generation off.
Run with one or more recording folders. See RayTracing/docs/lighting-tests.md for the route.
"""

import argparse
import re
import sys
from dataclasses import dataclass
from itertools import pairwise
from pathlib import Path
from statistics import median

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import frame_spikes

START = re.compile(r"(?=^\d\d:\d\d:\d\d:\d{3} .*?\d+ frames in [\d.]+ s\. Per frame: culling)", re.M)
CAMERA = re.compile(r"Camera at (-?\d+) (-?\d+) (-?\d+), heading")
GPU = (
    r"GPU time of our work: ([\d.]+) ms a present .*?scenes at the light draws ([\d.]+),"
    r".*?our ambient light's ([\d.]+):.*?direct light ([\d.]+)\)"
)


@dataclass(frozen=True)
class Window:
    stamp: str
    camera: tuple[int, ...]
    fit: int
    missed: int
    placed: int
    eligible: int
    mean: float
    slowest: float
    gpu: float
    scene: float
    ambient: float
    direct: float
    budget: int
    used: int
    drawn: int
    kept: int

    @property
    def seconds(self):
        h, m, s, ms = map(int, self.stamp.split(":"))
        return h * 3600 + m * 60 + s + ms / 1000


def parse(block):
    def one(pattern):
        matches = list(re.finditer(pattern, block))
        if len(matches) != 1:
            raise ValueError(f"{block[:12]}: expected one match for {pattern}")
        return matches[0].groups()

    times = frame_spikes.windows(block)
    if len(times) != 1 or not 0 < times[0]["mean"] <= times[0]["slowest"] + 0.06:
        raise ValueError(f"{block[:12]}: invalid present timing")
    fit, missed = map(int, one(r"judged to fit (\d+) times this window, not to (\d+)"))
    placed, eligible = map(int, one(r"held (\d+) of the (\d+) control points"))
    budget, used = map(int, one(r"video memory: budget (\d+) MB, in use (\d+) MB"))
    drawn, kept = map(int, one(r"SampleGIs at most (\d+) drawn and (\d+) kept"))
    gpu, scene, ambient, direct = map(float, one(GPU))
    if fit + missed == 0 or eligible == 0 or placed > eligible or min(gpu, scene, ambient, budget, used) <= 0:
        raise ValueError(f"{block[:12]}: incomplete scene or GPU sample")
    return Window(
        block[:12],
        tuple(map(int, one(CAMERA))),
        fit,
        missed,
        placed,
        eligible,
        times[0]["mean"],
        times[0]["slowest"],
        gpu,
        scene,
        ambient,
        direct,
        budget,
        used,
        drawn,
        kept,
    )


def forest(text):
    calls = [line for line in text.splitlines() if "slDLSSGSetOptions frame=" in line]
    if not calls or any(re.findall(r" mode=(\d+)", line) != ["0"] or not line.endswith("result=0") for line in calls):
        raise ValueError("Need confirmed frame generation off")
    blocks = START.split(text)[1:]
    indices = []
    for i, block in enumerate(blocks):
        camera = CAMERA.search(block)
        if camera and 35500 < int(camera[1]) < 37000 and -20000 < int(camera[2]) < -18000:
            indices.append(i)
    if len(indices) < 10 or indices[-1] - indices[0] + 1 != len(indices):
        raise ValueError("Need an uninterrupted forest sequence")
    first, last = indices[0], indices[-1]
    if first == 0 or last + 1 >= len(blocks):
        raise ValueError("Missing transition at the airfield")
    for i in (first - 1, last + 1):
        air = CAMERA.search(blocks[i])
        if not air or not (-106000 < int(air[1]) < -102000 and -206000 < int(air[2]) < -202000):
            raise ValueError("Expected an airfield view on each side")
    rows = [parse(blocks[i]) for i in indices]
    airfield = parse(blocks[last + 1])
    if any(not 0.95 <= (b.seconds - a.seconds) % 86400 <= 1.25 for a, b in pairwise([*rows, airfield])):
        raise ValueError("Missing or irregular one-second windows")
    if rows[0].camera[0] >= 36100 or rows[-1].camera[0] < 36500:
        raise ValueError("Incomplete movement through the forest")
    return rows, airfield


def report(folder):
    if not (folder / "film.csv").read_text(encoding="utf-8").startswith("# unfilmed,"):
        raise ValueError("Use an unfilmed run")
    rows, airfield = forest((folder / "ReShade.log").read_text(encoding="utf-8", errors="replace"))
    print(folder)
    for label, part in (("entry", rows[:2]), ("interior", rows[2:-1]), ("last", rows[-1:]), ("return", [airfield])):
        print(
            f"{label}: {len(part)} windows, {sum(r.missed for r in part)}/{sum(r.fit + r.missed for r in part)} failed scene checks, "
            f"slowest {max(r.slowest for r in part):.1f} ms, peak {max(r.used for r in part)} MB, "
            f"least budget left {min(r.budget - r.used for r in part)} MB"
        )
    print(f"Airfield return: {airfield.placed}/{airfield.eligible} eligible points placed")
    steady = rows[2:-1]
    print(
        "Median window means (ms):",
        " ".join(
            f"{key} {median(getattr(r, key) for r in steady):.3f}"
            for key in ("mean", "gpu", "scene", "ambient", "direct")
        ),
    )
    print(f"Eligible points {min(r.eligible for r in steady)} to {max(r.eligible for r in steady)}")
    peak = max(steady, key=lambda r: r.direct)
    print(f"Peak direct {peak.direct:.3f} ms at {peak.camera}, {peak.drawn} lamps drawn, {peak.kept} kept")
    if any(r.missed or r.placed != r.eligible for r in steady):
        raise ValueError("Scene fit or placement loss inside the forest")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    for folder in parser.parse_args().folders:
        report(folder)
