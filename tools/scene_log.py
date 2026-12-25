"""How our copy of the scene did over game sessions, by their logs, a line each (any Python).

tools/scene_log.py LOG_OR_FOLDER ... [--least 95]

fit     how many of the judgements of our scene against the picture went well, and how many of their points our rays met
        nearer than the picture has them, farther, or not at all: the mean of the log's windows and the worst. What is
        missing from our scene shows here before it does to the eye: Chapter 10's airstrip without its ground had 27% of
        them right, with it 99.7% (RayTracing/docs/recon.md, "Props drawn twice"). Loads and cuts cost a few always.
memory  how full the scene's pools got, what was dropped or left out for room, the most video memory in use.
sky     the last sky's colour in nits, and by what.

The exit code is 1 where fewer than --least % of a session's judgements went well. tools/chapter_tour.py prints the line
after each tour.
"""

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

JUDGED = re.compile(
    r"judged to fit (\d+) times this window, not to (\d+); the last judgement's (\d+) points nearer than 100 m: ours "
    r"within 1% (\d+), nearer (\d+), farther (\d+), no hit (\d+)"
)
POOLS = re.compile(r"soup (\d+) of (\d+) MB, BLAS memory (\d+) of (\d+) MB")
SKY = re.compile(
    r"The sky (\S+) (\S+) (\S+) nits( \(none seen yet[^)]*\)|, updated \d+ times)?( by the bake as it is stored)?"
)


@dataclass
class Session:
    fit: int = 0
    unfit: int = 0
    nearer: list[float] = field(default_factory=list)
    farther: list[float] = field(default_factory=list)
    missed: list[float] = field(default_factory=list)
    soup: int = 0
    blas: int = 0
    sizes: tuple[str, str] = ("?", "?")
    dropped: int = 0
    no_room: int = 0
    groups: int = 0
    video: int = 0
    sky: str = "no sky"

    def share(self):
        """The share of the judgements that went well, in %; 100 where there were none."""
        return 100 * self.fit / (self.fit + self.unfit) if self.fit + self.unfit else 100.0


def number(pattern, line):
    found = re.search(pattern, line)
    return int(found[1]) if found else 0


def read(log):
    s = Session()
    with open(log, encoding="utf-8", errors="replace") as lines:
        for line in lines:
            if "judged to fit" in line and (found := JUDGED.search(line)):
                fit, unfit, points, _, nearer, farther, missed = map(int, found.groups())
                s.fit += fit
                s.unfit += unfit
                if points:
                    s.nearer.append(nearer / points)
                    s.farther.append(farther / points)
                    s.missed.append(missed / points)
            if "video memory: budget" in line:
                s.video = max(s.video, number(r"video memory: budget.*?in use (\d+) MB", line))
            if "BLAS memory" in line and (found := POOLS.search(line)):
                s.soup, s.blas = max(s.soup, int(found[1])), max(s.blas, int(found[3]))
                s.sizes = (found[2], found[4])
                s.dropped += number(r"for room (\d+)\)", line)
                s.no_room += number(r"no room (\d+)", line)
                s.groups = max(s.groups, number(r"\), (\d+) in use", line))
            if "The sky " in line and (found := SKY.search(line)):
                s.sky = "sky " + " ".join(f"{float(nits):,.0f}" for nits in found.groups()[:3]) + " nits"
                s.sky += "".join(part or "" for part in found.groups()[3:])
    return s


def describe(name, s):
    def of(shares):
        return f"{100 * sum(shares) / len(shares):.2f}% ({100 * max(shares):.1f}%)" if shares else "-"

    return (
        f"{name}: our scene fits {s.fit} times, not {s.unfit} ({s.share():.1f}%); of its points nearer {of(s.nearer)}, "
        f"farther {of(s.farther)}, missed {of(s.missed)}; soup {s.soup}/{s.sizes[0]}, BLAS {s.blas}/{s.sizes[1]} MB, "
        f"{s.groups} groups, dropped for room {s.dropped}, copies without room {s.no_room}; video memory {s.video} MB; "
        f"{s.sky}"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--least", type=float, default=0)
    args = parser.parse_args()
    worst = 100.0
    for path in args.logs:
        log = path / "ReShade.log" if path.is_dir() else path
        session = read(log)
        worst = min(worst, session.share())
        print(describe(log.parent.name if log.name == "ReShade.log" else log.stem, session))
    return 1 if worst < args.least else 0


if __name__ == "__main__":
    sys.exit(main())
