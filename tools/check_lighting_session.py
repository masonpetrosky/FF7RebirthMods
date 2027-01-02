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
        r"Local shadows ours \(unshadowed (?:on|off)\): shadowed draws (\d+), Tier 1 passes (\d+), "
        r"Tier 2 passes (\d+), skipped (\d+)"
    ),
    "ao": re.compile(
        r"AO ours \(1 rays a pixel, radius now 90 cm, strength 0\.80, power 1\.00\): "
        r"the game's resolves (\d+), first readers after them (\d+), our passes (\d+), skipped (\d+)"
    ),
    "skin": re.compile(
        r"Subsurface guide for Ray Reconstruction: the game's recombine draws (\d+), guides made (\d+), skipped (\d+)"
    ),
    "stale": re.compile(r"Stale decodes .*?: dropped (\d+)"),
}


# Who makes the AO while global illumination and reflections are both ours (addon_state.hpp, AmbientTraced).
AO_BESIDE = "the game's beside our bounced light and reflections"
DIRECT = "Direct light in one pass "


def direct_counts(block: str, mode: str, frames: int) -> tuple[int, int, int, int]:
    """Current builds replace the sun and lamps together for PT and for RT with GI and shadows."""
    label = {"pt": "on", "rt": "on for ray tracing's lamps and sun", "default": "off"}[mode]
    matches = re.findall(
        rf"{DIRECT}{label}: our passes (\d+), skipped (\d+); "
        r"game draws skipped: local lights (\d+), local projections (\d+), sun (\d+); "
        r"our scene judged after them (\d+) times",
        block,
    )
    if len(matches) != 1 or block.count(DIRECT) != 1:
        raise ValueError(f"expected one direct lighting report for {mode}")
    passes, skipped, lamps, projections, sun, late = map(int, matches[0])
    expected = 0 if mode == "default" else frames
    if skipped or late or passes != expected or sun != expected or (not expected and (lamps or projections)):
        raise ValueError(f"wrong direct light counts for {mode} in {frames} frames: {matches[0]}")
    return passes, lamps, projections, sun


def check_block(lines: str, totals: Counter[str], *, mode: str = "default", quality: bool = False) -> None:
    for name, pattern in FIELDS.items():
        if mode == "pt" and name in ("sun", "local", "ao"):
            continue
        if name == "ao":
            text = pattern.pattern.replace("ours", "ours" if mode == "default" else AO_BESIDE)
            pattern = re.compile(text.replace("1 rays", "2 rays") if quality else text)
        matches = list(pattern.finditer(lines))
        if len(matches) != 1:
            raise ValueError(f"{name}: expected one set of counters, found {len(matches)}")
        values = tuple(map(int, matches[0].groups()))
        draws, skipped = values[0], values[-1]
        if skipped or (name != "stale" and values[1] != draws):
            raise ValueError(f"{name}: missed work or stale geometry {values}")
        if name == "ao" and values[2] != (draws if mode == "default" else 0):
            raise ValueError(f"{name}: unexpected pass count {values}")
        totals[name] += draws


def check_fallback(text: str) -> None:
    """A frame in the game's own light flickers beside ours. The flight has some 50 of them after its cuts, 0.6%.

    On 2026-12-26 four builds left 11-16% of it to the game (the people of every second frame were missing from our
    scene), and this check only counted them.
    """
    refused = sum(map(int, re.findall(r"Batches left out for want of room: (\d+)", text)))
    if refused:
        raise ValueError(f"{refused} frames' characters and props left out of our scene")
    fits = re.findall(r"judged to fit (\d+) times this window, not to (\d+)", text)
    missed, judged = sum(int(b) for _, b in fits), sum(int(a) + int(b) for a, b in fits)
    if missed * 50 > judged:
        raise ValueError(f"the game's light in {missed} of {judged} frames, where our scene did not fit the picture")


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


def check_renderer(block: str, totals: Counter[str], frames: int, path: bool, *, before_water: bool = False) -> None:
    """Both modes use the probes and resolve. Earlier builds replaced direct light only in PT."""

    def counts(pattern: str) -> tuple[int, ...]:
        matches = re.findall(pattern, block)
        if len(matches) != 1:
            raise ValueError(f"expected one renderer report matching {pattern}, got {len(matches)}")
        return tuple(map(int, matches[0]))

    engine = r"PathIndirect \(Software-SER 3-pass\)" if path else "RR per-pixel indirect"
    diffuse = counts(
        rf"Ambient light ours \({engine}\): SampleGI's dispatches (\d+), "
        r"our passes (\d+), skipped (\d+); the composite's clone bound (\d+) times"
    )
    if diffuse != (frames, frames, 0, frames):
        raise ValueError(f"missing indirect light in {frames} frames: {diffuse}")
    # A place whose sun we know and one lit by the sky the picture shows have a sky; a room without either has none.
    if re.search(
        r"The sky [\d.e+ -]+ nits \((by the sun|by the clouds before the sun|as the picture shows it)\)", block
    ) or re.search(r"The sky [\d.e+ -]+ nits, updated [1-9]\d* times \(over the window ", block):
        # The earlier Chapter 12 benchmark recorded a positive update count instead of a source.
        totals["sky_windows"] += 1
    elif re.search(r"The sky [\d.e+ -]+ nits \(no sun, and none seen yet\)", block):
        totals["room_windows"] += 1
    else:
        raise ValueError("no line on the sky that lights the place")
    if re.search(r"Health: .*?not finite [1-9]\d*", block):
        raise ValueError("non-finite probe light")
    totals["gi"] += diffuse[1]
    spec = counts(
        r"Reflections \(stage 6\) ours .*?SSR draws (\d+), our rays (\d+), "
        r"ours into its SSR texture (\d+), skipped (\d+)"
    )
    if spec != (frames, 0 if path else frames, frames, 0):
        raise ValueError(f"wrong reflection path for {frames} frames: {spec}")
    totals["reflections"] += spec[2]
    # Before the combined RT dispatch existed this line was absent. On current
    # builds ensure we actually exercised the combined variant, including at cuts.
    if "RT GI and reflections sampled together" in block:
        combined = re.findall(r"RT GI and reflections sampled together (\d+) times", block)
        if combined != [str(0 if path else frames)]:
            raise ValueError(f"wrong number of joint RT dispatches in {frames} frames: {combined}")
        totals["joint_rt"] += int(combined[0])
    if before_water:
        totals["before_water"] += 1
    else:
        water = counts(r"Water reflections: draws (\d+), passes (\d+), skipped (\d+)")
        if water[0] != water[1] or water[2]:
            raise ValueError(f"missed water draw: {water}")
        totals["water"] += water[1]
    if DIRECT in block:
        passes, lamps, _, _ = direct_counts(block, "pt" if path else "rt", frames)
        totals.update(direct=passes, lamps=lamps)
    elif path:
        direct = counts(
            r"PathTraced direct light \(stage 7\) on: our passes (\d+), skipped (\d+); "
            r"game draws skipped: local lights (\d+), local projections (\d+), sun (\d+)"
        )
        if direct[:2] != (frames, 0) or direct[4] != frames:
            raise ValueError(f"direct light pass or replacement missing in {frames} frames: {direct}")
        totals.update(direct=direct[0], lamps=direct[2])
    if path:
        for label in ("Sun shadows", "Local shadows", "AO"):
            if f"{label} the game's" not in block:
                raise ValueError(f"{label} RT switch still enabled during path tracing")
    elif "PathTraced direct light (stage 7) on:" in block:
        raise ValueError("path-traced direct lighting enabled during RT")
    # These counters are read back asynchronously. Report the fallback separately
    # from recorded dispatches. A camera cut can legitimately invalidate the match.
    good, missed = counts(r"judged to fit (\d+) times this window, not to (\d+)")
    totals.update(fit=good, unfit=missed)


def check_meshlets(block: str, totals: Counter[str]) -> None:
    """Check optional opaque prop counters. Many shots contain no LocalVF prepass at all."""
    for line in block.splitlines():
        if "LocalVF cache this window:" in line:
            counts = re.search(
                r"(\d+) views, (\d+) placed, (\d+) copies, (\d+) misses, "
                r"(\d+) built, (\d+) deferred, (\d+) invalid",
                line,
            )
            if not counts or int(counts[7]):
                raise ValueError(f"bad LocalVF geometry: {line}")
            totals.update(meshlet_placed=int(counts[2]), meshlet_misses=int(counts[4]), meshlet_built=int(counts[5]))
            continue
        if "Opaque LocalVF meshlets this window:" not in line:
            continue
        found = re.search(
            r"(\d+) sections, (\d+) list (?:builds|decodes), (\d+) skipped, "
            r"(\d+) visible triangles, (\d+) (?:lists|views) over capacity",
            line,
        )
        allocation = re.search(r"Skipped for mixed views (\d+), allocation (\d+)", line)
        if not found or int(found[3]) or int(found[5]) or (allocation and any(map(int, allocation.groups()))):
            raise ValueError(f"missing or incomplete LocalVF geometry: {line}")
        totals.update(meshlet_sections=int(found[1]), meshlet_lists=int(found[2]), meshlet_triangles=int(found[4]))


def shown_in_window(block: str, rendered: int) -> int:
    """FrameClock accepts a new frame after skipping at most twelve generated presents."""
    header = block.split("\n", 1)[0]
    if "Shown:" not in header:
        return rendered
    match = re.search(r"Shown: (\d+) frames \(frame generation\)", header)
    if not match or not rendered < int(match[1]) <= 13 * rendered:
        raise ValueError(f"invalid shown-frame count for {rendered} rendered frames")
    return int(match[1])


def check_session(
    log: str,
    *,
    flight: bool = False,
    mode: str = "default",
    quality: bool = False,
    check_shown: bool = False,
    dry_start: bool = False,
) -> Counter[str]:
    """Count eligible draws in complete lighting windows and accepted guides between RR samples."""
    if re.search(r"\|\s*ERROR\s*\|", log):
        raise ValueError("ReShade logged an error")
    _, marker, text = log.partition(START)
    if not marker:
        raise ValueError("no soft-edge guide reached RR")
    for bindings, blends in re.findall(r"GPU recordings: .*?skipped (\d+) bindings and (\d+) blends", text):
        if int(bindings) or int(blends):
            raise ValueError(f"GPU recording unavailable: {bindings} bindings and {blends} blends skipped")
    exhausted = sum(map(int, re.findall(r"left opaque for want of room (\d+)", text)))
    if exhausted:
        raise ValueError(f"mask pool exhausted: {exhausted} draws left opaque")
    for warning in (
        "no colour before transparency (",
        "this frame uses the game's DLSS",
        "evaluation failed",
        "Ray tracing: OFF",
        "Ray Tracing: Lighting: ",
        "Ray Tracing: GPU crash report",
    ):
        if warning in text:
            raise ValueError(f"interruption after the first guide: {warning}")
    totals: Counter[str] = Counter()
    check_inputs(text, totals)
    blocks = list(BLOCK.finditer(text))
    # ReportWater starts when the first water pipeline is discovered. Inside the inn this happens
    # only on turning to the windows. Require a report later, then one per block without gaps.
    first_water = text.find("Water reflections:") if dry_start else -1
    if dry_start and (flight or mode == "default" or first_water < 0):
        raise ValueError("a dry start requires a later water report in a non-flight RT or PT session")
    modern = DIRECT in text
    for i, header in enumerate(blocks):
        if not i:  # straddles scene start
            continue
        end = blocks[i + 1].start() if i + 1 < len(blocks) else len(text)
        block = text[header.end() : end]
        if modern and DIRECT not in block:
            raise ValueError("missing direct lighting report")
        if modern and mode == "default":
            direct_counts(block, mode, int(header[1]))
        if check_shown:
            totals["shown"] += shown_in_window(block, int(header[1]))
        check_meshlets(block, totals)
        check_block(block, totals, mode=mode, quality=quality)
        if mode in ("rt", "pt"):
            check_renderer(block, totals, int(header[1]), mode == "pt", before_water=first_water >= end)
        totals.update(windows=1, frames=int(header[1]))
    if not totals["frames"] or (mode != "pt" and not totals["ao"]):
        raise ValueError("no full lighting interval")
    uses_direct = mode == "pt" or (modern and mode == "rt")
    if (
        flight
        and mode != "pt"
        and (totals["direct" if uses_direct else "sun"] != totals["frames"] or totals["ao"] != totals["frames"])
    ):
        raise ValueError("expected one sun pass and one AO resolve every flight frame")
    light = ("direct", "lamps") if uses_direct else ("sun", "local")
    if flight and not all(totals[name] for name in (*light, "skin", "packed", "wide")):
        raise ValueError("incomplete flight coverage: need direct lights, skin and both RR formats")
    if flight and mode != "default" and (not totals["water"] or not totals["fit"]):
        raise ValueError("missing water or accepted geometry")
    if mode in ("rt", "pt"):
        # A pending pipeline draws with the game's shader and is absent from the patched draw counters.
        # The two clone pipelines can still be compiling in an intermediate report.
        water = re.findall(r"Water reflections:[^\r\n]*Pipelines: known (\d+), clones (\d+), refused (\d+)", text)
        early = re.findall(r"Binds before the clones were ready: (\d+)", text)
        if early:
            totals["water_early_binds"] = int(early[-1])
        if water:
            known, cloned, refused = map(int, water[-1])
            totals.update(water_known=known, water_cloned=cloned, water_refused=refused)
        if flight and (
            not totals["water_known"] or totals["water_cloned"] != totals["water_known"] or totals["water_refused"]
        ):
            raise ValueError("incomplete water pipelines at the last flight report")
    if flight:
        import check_cabin

        check_fallback(text[blocks[1].start() :])  # past the block that straddles the scene's start
        if not check_cabin.find_shot(text, check_cabin.FIRST_SHOT):
            raise ValueError("missing the Chapter 12 flight camera sequence")
    return totals


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument(
        "--flight", action="store_true", help="require the Chapter 12 cuts, both formats, skin and both shadow types"
    )
    parser.add_argument(
        "--mode",
        choices=("default", "rt", "pt"),
        default="default",
        help="shadows and AO, all four RT effects, or path tracing",
    )
    parser.add_argument("--quality", action="store_true", help="expect Quality AO for RT")
    parser.add_argument(
        "--dry-start",
        action="store_true",
        help="interior RT or PT run where the first water pipeline is discovered partway through the session",
    )
    parser.add_argument(
        "--check-shown",
        action="store_true",
        help="check per-window frame generation counts (before the fix they accumulated)",
    )
    args = parser.parse_args()
    try:
        totals = check_session(
            args.log.read_text(encoding="utf-8-sig", errors="replace"),
            flight=args.flight,
            mode=args.mode,
            quality=args.quality,
            check_shown=args.check_shown,
            dry_start=args.dry_start,
        )
    except ValueError as error:
        parser.error(str(error))
    print(
        f"Lighting: {totals['frames']} frames in {totals['windows']} windows, "
        f"sun {totals['sun']}, local {totals['local']}, AO {totals['ao']}, skin {totals['skin']}, no skips."
    )
    if args.check_shown:
        print(f"Shown frames across those windows: {totals['shown']}")
    if totals["meshlet_sections"]:
        print(
            f"LocalVF {totals['meshlet_sections']} sections, {totals['meshlet_lists']} lists, "
            f"{totals['meshlet_triangles']} triangles, no overflows."
        )
    if args.mode != "default":
        print(f"Calibration in {totals['room_windows']} indoor and {totals['sky_windows']} sky windows.")
        print(
            f"GI {totals['gi']}, reflections {totals['reflections']}, water {totals['water']}, "
            f"direct {totals['direct']}, geometry accepted {totals['fit']}, game fallback {totals['unfit']}."
        )
        if totals["before_water"]:
            print(f"Windows before the first water report (water unmeasured): {totals['before_water']}.")
        if totals["water_known"]:
            print(f"Water pipeline pairs ready {totals['water_cloned']}/{totals['water_known']}.")
        if "water_early_binds" in totals:
            print(f"Game pipeline binds before the water clones were ready {totals['water_early_binds']}.")
    print(
        f"RR: {totals['evaluations']} evaluations between samples, "
        f"{totals['packed']} packed and {totals['wide']} RGBA16F guides, no fallbacks."
    )


if __name__ == "__main__":
    main()
