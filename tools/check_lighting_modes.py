"""Check every RT combination and both PT presets in Kalm across three sessions.

Start with the game and RenderDoc closed. Use a different output directory
for each part. Part 1, 2 and 3 each cover 27 of the 81 combinations, both PT
presets and the game control. Without --replay, read only the saved log.
"""

import argparse
import re
import time
from collections import Counter
from itertools import product
from pathlib import Path

import check_lighting_session as audit

NAMES = ("GI", "reflections", "shadows", "AO")
PRESETS = {"x": "off", "p": "Performance", "q": "Quality"}
BITS = (8, 16, 3, 4)
# The lamps of the save's view that the game shadows by nothing: with bounced light or reflections of ours they cast.
UNSHADOWED_LAMPS = 20
LOCAL_DRAWS = 39  # All light draws in this fixed view, including ones without their own projection.
GUIDE_TAIL = 9  # AtSubsurfaceDrawImpl still answers the last request at draw offsets 0 through kSssAskedDraws.
STEP = re.compile(r"Frame capture step (\d+)/(\d+): (\w+) \(1 frames?, settle \d+\)")


def choices(part: int) -> list[str]:
    # Mix all four controls in each part. Keep each CaptureSequence
    # within ReadIniString's 2047-character limit.
    rt = ["rt_" + "".join(p) for p in product("xpq", repeat=4) if sum(map("xpq".index, p)) % 3 == part - 1]
    return ["game_a", *rt[:9], "pt_p", *rt[9:18], "pt_q", *rt[18:], "game_end"]


def controls(name: str) -> str:
    if name.startswith("game"):
        return "enabled=0"
    if name == "pt_p":
        # Conflicting stored RT settings have no say in the PT preset.
        return "path_traced=1,quality_mask=31"
    if name == "pt_q":
        return "path_traced=1,quality_mask=32,gi=0,reflections=0,sun=0,local=0,ao=0"
    states = name[3:]
    # Even set Quality on the unchecked effects. No work may run for them.
    quality = sum(bit for bit, state in zip(BITS, states, strict=True) if state != "p")
    disabled = [
        s for s, state in zip(("gi=0", "reflections=0", "sun=0,local=0", "ao=0"), states, strict=True) if state == "x"
    ]
    return ",".join([f"quality_mask={quality}", *disabled])


def sequence(part: int) -> str:
    steps = []
    for name in choices(part):
        settle = 310 if name.startswith("game") or name[3:5] == "xx" else 245
        steps.append(f"{name}:1:{settle}:scale=8,{controls(name)}")
    result = ";".join(steps)
    if len(result) > 2047:
        raise ValueError("Profile sequence would be truncated")
    return result


def description(name: str) -> str:
    if name.startswith("game"):
        return "game lighting"
    if name.startswith("pt_"):
        return f"Path tracing, {PRESETS[name[-1]]}"
    return "Ray tracing, " + ", ".join(f"{key} {PRESETS[p]}" for key, p in zip(NAMES, name[3:], strict=True))


def verify_counters(name: str, frames: int, block: str, *, first_window: bool = False) -> None:
    def require(pattern: str, *counts: int) -> None:
        matches = [tuple(map(int, m.groups())) for m in re.finditer(pattern, block)]
        if matches != [counts]:
            raise ValueError(f"{name} expected {counts} for {pattern}, found {matches}")

    if frames <= 0:
        raise ValueError(f"{name} has an empty window")
    pt = name.startswith("pt_")
    gi, reflections, shadows, ao = name[3:] if name.startswith("rt_") else "xxxx"
    # This save has one eligible sun and one shadowed local draw each frame.
    modern = audit.DIRECT in block
    combined = modern and gi != "x" and shadows != "x"
    draws = 0 if pt or combined else frames
    shadow_frames = draws if shadows != "x" else 0
    require(
        audit.FIELDS["sun"].pattern.replace("ours", "ours" if shadows != "x" else "the game's"), draws, shadow_frames, 0
    )
    require(
        audit.FIELDS["local"].pattern.replace("ours", "ours" if shadows != "x" else "the game's"),
        draws,
        shadow_frames,
        UNSHADOWED_LAMPS * shadow_frames if gi != "x" or reflections != "x" else 0,
        0,
    )
    beside = pt or (gi != "x" and reflections != "x")  # they bring their own
    owner = audit.AO_BESIDE if beside else "the game's" if ao == "x" else "ours"
    pattern = audit.FIELDS["ao"].pattern.replace("ours", owner)
    passes = frames if owner == "ours" else 0
    require(pattern.replace("1 rays", "2 rays" if ao == "q" else "1 rays"), frames, frames, passes, 0)
    # With automatic RR there are no guide requests in the game or all-off controls.
    guides = 0 if modern and (name.startswith("game") or name == "rt_xxxx") else frames
    if guides == 0 and first_window and name.startswith("game"):
        # If the switch came just before a report, the last request can extend into the next one.
        match = audit.FIELDS["skin"].search(block)
        if match and int(match[2]) <= min(frames, GUIDE_TAIL):
            guides = int(match[2])
    require(audit.FIELDS["skin"].pattern, frames, guides, 0)
    require(audit.FIELDS["stale"].pattern, 0)

    diffuse = pt or gi != "x"
    glossy = pt or reflections != "x"
    indirect = frames if diffuse or glossy else 0
    engine = (
        "PathIndirect (Software-SER 3-pass)"
        if pt
        else "RR per-pixel indirect"
        if diffuse
        else "reflection lighting only"
        if glossy
        else "off"
    )
    owner = "ours" if diffuse else "the game's"
    require(
        rf"Ambient light {owner} \({re.escape(engine)}\): SampleGI's dispatches (\d+), our passes (\d+), "
        r"skipped (\d+); the composite's clone bound (\d+) times",
        frames,
        indirect,
        0,
        indirect,
    )
    owner = "ours" if glossy else "the game's"
    require(
        rf"Reflections \(stage 6\) {owner} .*?SSR draws (\d+), our rays (\d+), "
        r"ours into its SSR texture (\d+), skipped (\d+)",
        frames,
        frames if glossy and not pt else 0,
        frames if glossy else 0,
        0,
    )
    require(r"RT GI and reflections sampled together (\d+) times", frames if not pt and diffuse and glossy else 0)
    if modern:
        mode = "pt" if pt else "rt" if combined else "default"
        passes, lamps, projections, _ = audit.direct_counts(block, mode, frames)
        if (lamps, projections) != (LOCAL_DRAWS * passes, passes):
            raise ValueError(f"{name} wrong lamp draws or projections: {lamps}, {projections} for {passes} passes")
    elif pt:
        require(
            r"PathTraced direct light \(stage 7\) on: our passes (\d+), skipped (\d+); "
            r"game draws skipped: local lights \d+, local projections \d+, sun (\d+)",
            frames,
            0,
            frames,
        )
    elif "PathTraced direct light (stage 7) on:" in block:
        raise ValueError(f"{name} still has PT direct lighting")


def check(text: str, part: int) -> Counter:
    markers = list(STEP.finditer(text))
    wanted = choices(part)
    expected = [(str(i), str(len(wanted)), name) for i, name in enumerate(wanted, 1)]
    if [m.groups() for m in markers] != expected:
        raise ValueError("Unexpected capture order or incomplete run")
    totals = Counter()
    text = text[markers[0].start() :]
    if re.search(
        r"\|\s*ERROR\s*\||Frame capture cancelled|GPU crash report written|non-finite light|Health: .*?not finite [1-9]",
        text,
    ):
        raise ValueError("Renderer or capture error during the run")
    audit.check_inputs(text, totals)
    modern = audit.DIRECT in text
    starts = list(STEP.finditer(text))
    for i, m in enumerate(starts):
        name = m[3]
        step = text[m.end() : starts[i + 1].start() if i + 1 < len(starts) else len(text)]
        lines = list(re.finditer(r"Ray Tracing: Lighting: (.+)\.", step))
        if not lines or lines[0][1] != description(name):
            raise ValueError(f"{name} expected {description(name)}, got {[line[1] for line in lines]}")
        # The last step restores the initial profile. The first report at
        # every switch still contains work recorded by the previous mode.
        if len(lines) > 1:
            if name != "game_end":
                raise ValueError(f"Unexpected lighting change during {name}")
            step = step[: lines[1].start()]
        windows = list(audit.BLOCK.finditer(step))
        if len(windows) < 2:
            raise ValueError(f"{name} needs a complete logging window")
        for j, window in enumerate(windows[1:], 2):
            block = step[window.end() : windows[j].start() if j < len(windows) else len(step)]
            frames = int(window[1])
            if modern and audit.DIRECT not in block:
                raise ValueError(f"{name} missing direct lighting report")
            verify_counters(name, frames, block, first_window=j == 2)
            if modern:
                # Only count complete reports. Scene checks arrive asynchronously and may straddle switches.
                fits = re.findall(r"judged to fit (\d+) times this window, not to (\d+)", block)
                if len(fits) != 1:
                    raise ValueError(f"{name} missing or duplicate scene fit report")
                totals.update(fit=int(fits[0][0]), unfit=int(fits[0][1]))
            totals.update(windows=1, frames=frames)
        if f"Frame capture step written: {name} (" not in text:
            raise ValueError(f"Missing saved frame for {name}")
        totals["rt" if name.startswith("rt_") else "pt" if name.startswith("pt_") else "off"] += 1
    return totals


def replay(folder: Path, part: int, *, addon: Path | None = None, device_profile: Path | None = None) -> None:
    import cabin_sweep
    import check_place
    import game

    save = Path(__file__).resolve().parents[1] / "build/test_saves/kalm_ch2_start.sav"
    if not save.is_file():
        raise ValueError(f"Missing {save}")
    settings = cabin_sweep.lighting_settings("rt")
    settings.update({"FrameLimit/DynamicFG": "0", "FrameLimit/Limit": "0"})
    settings.update(CaptureKey="220", CaptureSequence=sequence(part), DumpFolder=str(folder))

    def capture(started):
        time.sleep(15)
        if not game.game_in_front() or not game.tap(220, False, 0):
            return False
        done = "Frame capture step written: game_end ("
        if not game.wait_for(
            started,
            lambda s: any(key in s for key in (done, "Frame capture cancelled", check_place.CRASH)),
            360,
            "end of the mode sweep",
        ):
            return False
        return done in game.log_since(started) and game.game_in_front()

    if not check_place.replay(folder, save, capture, settings, addon=addon, device_profile=device_profile):
        raise RuntimeError("Incomplete run. Check ReShade.log and save restoration")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("part", type=int, choices=(1, 2, 3))
    parser.add_argument("--replay", action="store_true")
    parser.add_argument("--addon", type=Path, help="Temporarily install this build for the replay")
    parser.add_argument("--device-profile", type=Path, help="Temporarily use this saved graphics profile")
    args = parser.parse_args()
    if not args.replay and (args.addon or args.device_profile):
        parser.error("--addon and --device-profile require --replay")
    if args.replay:
        replay(args.folder.resolve(), args.part, addon=args.addon, device_profile=args.device_profile)
    counts = check((args.folder / "ReShade.log").read_text(encoding="utf-8"), args.part)
    print(f"Part {args.part} passed, {dict(counts)}")


if __name__ == "__main__":
    main()
