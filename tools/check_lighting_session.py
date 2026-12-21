"""Check a continuous RT + RR run from the first soft-edge guide through the last complete counters.

Use a scene where the game draws the soft fringe throughout, e.g. the Chapter 12 opening.
Menus, loading screens and RT toggles during the measured run invalidate this test. The first
ten-second lighting block can include loading. RR reports cumulative totals on another clock.
Only claim differences between successive counters, never infer coverage of an unreported tail.
For --flight, use the shared analysis Python. The Chapter 12 replay check uses check_cabin.
"""

import argparse
import re
from collections import Counter
from itertools import pairwise
from pathlib import Path

START = "Ray Reconstruction: the colour before the Vegetation and Hair Fix's soft edges"
BLOCK = re.compile(r"Ray Tracing: (\d+) frames in [\d.]+ s\. Per frame:")
INPUTS = re.compile(
    r"Ray Reconstruction: transparency inputs in (\d+) evaluations: packed (\d+), RGBA16F (\d+)\. "
    r"DLSS fallbacks since start: (\d+)\."
)
FIELDS = {
    "sun": re.compile(r"Sun shadows ours: sun draws (\d+), our passes (\d+), skipped (\d+)"),
    "local": re.compile(
        r"Local shadows ours \(unshadowed off\): shadowed draws (\d+), Tier 1 passes (\d+), "
        r"Tier 2 passes (\d+), skipped (\d+)"
    ),
    "ao": re.compile(
        r"AO ours \(1 rays a pixel, radius now 150 cm, strength 0\.80, power 1\.00\): "
        r"the game's resolves (\d+), first readers after them (\d+), our passes (\d+), skipped (\d+)"
    ),
    "skin": re.compile(
        r"Subsurface guide for Ray Reconstruction: the game's recombine draws (\d+), guides made (\d+), skipped (\d+)"
    ),
    "stale": re.compile(r"Stale decodes .*?: dropped (\d+)"),
}


def check_block(lines: str, totals: Counter[str]) -> None:
    for name, pattern in FIELDS.items():
        matches = list(pattern.finditer(lines))
        if len(matches) != 1:
            raise ValueError(f"{name}: expected one set of counters, found {len(matches)}")
        values = tuple(map(int, matches[0].groups()))
        draws, skipped = values[0], values[-1]
        if skipped or (name != "stale" and values[1] != draws):
            raise ValueError(f"{name}: missed work or stale geometry {values}")
        if (name == "local" and values[2] != 0) or (name == "ao" and values[2] != draws):
            raise ValueError(f"{name}: unexpected pass count {values}")
        totals[name] += draws


def check_inputs(text: str, totals: Counter[str]) -> None:
    readings = [tuple(map(int, m.groups())) for m in INPUTS.finditer(text)]
    if len(readings) < 2:
        raise ValueError("need at least two RR counter samples after the scene starts")
    if any(packed + wide > count for count, packed, wide, _ in readings):
        raise ValueError("more accepted transparency guides than RR evaluations")
    for previous, current in pairwise(readings):
        count, packed, wide, fallback = (a - b for a, b in zip(current, previous))
        if count <= 0 or min(packed, wide) < 0 or fallback or packed + wide != count:
            raise ValueError(f"RR coverage changed between {previous} and {current}")
        totals.update(evaluations=count, packed=packed, wide=wide)


def check_session(log: str, *, flight: bool = False) -> Counter[str]:
    """Count eligible draws in complete lighting windows and accepted guides between RR samples."""
    if re.search(r"\|\s*ERROR\s*\|", log):
        raise ValueError("ReShade logged an error")
    _, marker, text = log.partition(START)
    if not marker:
        raise ValueError("no soft-edge guide reached RR")
    for warning in (
        "no colour before transparency (",
        "this frame uses the game's DLSS",
        "evaluation failed",
        "Ray tracing: OFF",
    ):
        if warning in text:
            raise ValueError(f"interruption after the first guide: {warning}")
    totals: Counter[str] = Counter()
    check_inputs(text, totals)
    blocks = list(BLOCK.finditer(text))
    for i, header in enumerate(blocks):
        if not i:  # straddles scene start
            continue
        end = blocks[i + 1].start() if i + 1 < len(blocks) else len(text)
        check_block(text[header.end() : end], totals)
        totals.update(windows=1, frames=int(header[1]))
    if not totals["frames"] or not totals["ao"]:
        raise ValueError("no full lighting interval with AO")
    if flight and (totals["sun"] != totals["frames"] or totals["ao"] != totals["frames"]):
        raise ValueError("expected one sun pass and one AO resolve every flight frame")
    if flight and not all(totals[name] for name in ("sun", "local", "skin", "packed", "wide")):
        raise ValueError("incomplete flight coverage: need sun, local, skin and both RR formats")
    if flight:
        import check_cabin

        if not check_cabin.find_shot(text, check_cabin.FIRST_SHOT):
            raise ValueError("missing the Chapter 12 flight camera sequence")
    return totals


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--flight", action="store_true", help="require the Chapter 12 cuts, both formats, skin and both shadow types")
    args = parser.parse_args()
    try:
        totals = check_session(args.log.read_text(encoding="utf-8-sig", errors="replace"), flight=args.flight)
    except ValueError as error:
        parser.error(str(error))
    print(
        f"Lighting: {totals['frames']} frames in {totals['windows']} windows, "
        f"sun {totals['sun']}, local {totals['local']}, AO {totals['ao']}, skin {totals['skin']}, no skips."
    )
    print(
        f"RR: {totals['evaluations']} evaluations between samples, "
        f"{totals['packed']} packed and {totals['wide']} RGBA16F guides, no fallbacks."
    )


if __name__ == "__main__":
    main()
