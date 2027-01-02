"""Offline lighting log checks and mode sweep configuration. Run with the analysis Python."""

import sys
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_cabin
import check_lighting_modes as modes
import check_lighting_session
import check_place


def test_lighting_session():
    import numpy as np

    # One partial logging block spanning the load and one full block after it.
    scene = """Ray Reconstruction: the colour before the Vegetation and Hair Fix's soft edges
Ray Tracing: 800 frames in 10.0 s. Per frame:
Ray Reconstruction: transparency inputs in 5400 evaluations: packed 1007, RGBA16F 1. DLSS fallbacks since start: 926.
Ray Tracing: 750 frames in 10.0 s. Per frame:
Sun shadows ours: sun draws 750, our passes 750, skipped 0
Local shadows ours (unshadowed off): shadowed draws 80, Tier 1 passes 80, Tier 2 passes 0, skipped 0
AO ours (1 rays a pixel, radius now 90 cm, strength 0.80, power 1.00): the game's resolves 750, first readers after them 750, our passes 750, skipped 0.
Subsurface guide for Ray Reconstruction: the game's recombine draws 710, guides made 710, skipped 0.
Stale decodes (build 3 (7c)): dropped 0
Ray Reconstruction: transparency inputs in 7200 evaluations: packed 2805, RGBA16F 3. DLSS fallbacks since start: 926.
"""
    clocks = ("11:59:58:000", "12:00:02:010", "12:00:06:010", "12:00:07:680", "12:00:09:650", "12:00:11:830")
    scene += "".join(f"{clock} {check_cabin.CUT}\n" for clock in clocks)
    shown = scene.replace(
        "750 frames in 10.0 s. Per frame:", "750 frames in 10.0 s. Per frame: Shown: 3000 frames (frame generation)."
    )
    assert check_lighting_session.check_session(shown, check_shown=True)["shown"] == 3000
    for bad_count in ("0", "749", "22295", "unknown"):
        with np.testing.assert_raises(ValueError):
            check_lighting_session.check_session(shown.replace("3000", bad_count), check_shown=True)
    totals = check_lighting_session.check_session(scene, flight=True, check_shown=True)
    assert totals["shown"] == 750
    assert (totals["frames"], totals["local"], totals["packed"], totals["wide"]) == (750, 80, 1798, 2)
    beside = scene.replace("AO ours", f"AO {check_lighting_session.AO_BESIDE}").replace(
        "first readers after them 750, our passes 750", "first readers after them 750, our passes 0"
    )
    rt = (
        beside
        + """Ambient light ours (RR per-pixel indirect): SampleGI's dispatches 750, our passes 750, skipped 0; the composite's clone bound 750 times. The sky 4100 4600 6400 nits (by the sun).
Opaque LocalVF meshlets this window: 270 sections, 64 list builds, 0 skipped, 51211 visible triangles, 0 lists over capacity.
Health: 750 frames; not finite 0
Reflections (stage 6) ours (emissive on, 750 passes): the game's SSR draws 750, our rays 750, ours into its SSR texture 750, skipped 0.
Water reflections: draws 751, passes 751, skipped 0. Pipelines: known 3, clones 3, refused 0.
Our scene fits the view: judged to fit 748 times this window, not to 2
"""
    )
    totals = check_lighting_session.check_session(rt, flight=True, mode="rt")
    assert (totals["gi"], totals["reflections"], totals["water"], totals["unfit"]) == (750, 750, 751, 2)
    # No water pipeline until the camera turns to the inn windows. Do not forgive a later gap.
    block = rt[rt.index("Ray Tracing: 750 frames") :]
    dry_block = "".join(line for line in block.splitlines(keepends=True) if not line.startswith("Water reflections:"))
    dry = "".join(line for line in dry_block.splitlines(keepends=True) if "transparency inputs" not in line)
    inside = rt.replace(block, dry + block)
    mixed = check_lighting_session.check_session(inside, mode="rt", dry_start=True)
    assert (mixed["before_water"], mixed["gi"], mixed["water"]) == (1, 1500, 751)
    with np.testing.assert_raises_regex(ValueError, "Water reflections"):
        check_lighting_session.check_session(inside, mode="rt")
    with np.testing.assert_raises_regex(ValueError, "Water reflections"):
        check_lighting_session.check_session(inside + dry, mode="rt", dry_start=True)
    with np.testing.assert_raises_regex(ValueError, "later water report"):
        check_lighting_session.check_session(rt.replace(block, dry_block), mode="rt", dry_start=True)
    with np.testing.assert_raises_regex(ValueError, "non-flight"):
        check_lighting_session.check_session(inside, mode="rt", flight=True, dry_start=True)
    # The game's light in every seventh frame, or a batch of people left out: the flicker of 2026-12-26.
    for bad, reason in (
        (
            rt + "GPU recordings: 42 completed, 1 pending, peak 5, skipped 1 bindings and 0 blends.",
            "GPU recording unavailable",
        ),
        (
            rt + "GPU recordings: 42 completed, 1 pending, peak 5, skipped 0 bindings and 1 blends.",
            "GPU recording unavailable",
        ),
        (rt + "masks copied 533, given back 0, left opaque for want of room 7214", "mask pool exhausted"),
        (rt.replace("fit 748 times this window, not to 2", "fit 640 times this window, not to 110"), "110 of 750"),
        (rt + "Batches left out for want of room: 3; their builds took turns in the scratch 0 times.\n", "3 frames'"),
    ):
        try:
            check_lighting_session.check_session(bad, flight=True, mode="rt")
        except ValueError as error:
            assert reason in str(error), error
        else:
            raise AssertionError(f"expected rejection for {reason}")
    assert totals["meshlet_triangles"] == 51211 and totals["sky_windows"] == 1
    current = rt.replace("list builds", "list decodes").replace(
        "lists over capacity", "views over capacity. Skipped for mixed views 0, allocation 0"
    )
    current += (
        "LocalVF cache this window: 64 views, 9012 placed, 110 copies, 63 misses, "
        "3 built, 0 deferred, 0 invalid, 0 evicted, 1.96 MB resident.\n"
    )
    current += "RT GI and reflections sampled together 750 times.\n"
    data = check_lighting_session.check_session(current, flight=True, mode="rt")
    assert data["joint_rt"] == 750
    assert data["water_cloned"] == 3 and "water_early_binds" not in data
    compiling = current.replace(
        "Ray Tracing: 800 frames",
        "Water reflections: draws 1, passes 1, skipped 0. Pipelines: known 3, clones 1, refused 0.\n"
        "Ray Tracing: 800 frames",
    )
    compiling += "Binds before the clones were ready: 7.\n"
    assert check_lighting_session.check_session(compiling, flight=True, mode="rt")["water_early_binds"] == 7
    combinations = [name for part in (1, 2, 3) for name in modes.choices(part) if name.startswith("rt_")]
    assert len(set(combinations)) == len(combinations) == 3**4
    for part in (1, 2, 3):
        assert len(modes.sequence(part)) <= 2047
    with (
        patch.object(
            sys,
            "argv",
            [
                "check_lighting_modes.py",
                "trial",
                "2",
                "--replay",
                "--addon",
                "build.addon64",
                "--device-profile",
                "device.sav",
            ],
        ),
        patch.object(Path, "is_file", return_value=True),
        patch.object(check_place, "replay", return_value=False) as trial,
    ):
        try:
            modes.main()
        except RuntimeError as error:
            assert "Incomplete run" in str(error)
        else:
            raise AssertionError("An incomplete mode sweep passed")
        assert trial.call_args.kwargs == dict(addon=Path("build.addon64"), device_profile=Path("device.sav"))
        settings = trial.call_args.args[3]
        assert settings["CaptureSequence"] == modes.sequence(2)
        assert settings["FrameLimit/DynamicFG"] == settings["FrameLimit/Limit"] == "0"
    assert modes.controls("rt_pqqx") == "quality_mask=23,ao=0"
    assert modes.description("rt_pqqx") == "Ray tracing, GI Performance, reflections Quality, shadows Quality, AO off"
    kalm = current.replace("draws 80, Tier 1 passes 80", "draws 750, Tier 1 passes 750").replace("710", "750")
    kalm = kalm.replace("Tier 2 passes 0", f"Tier 2 passes {750 * modes.UNSHADOWED_LAMPS}")
    modes.verify_counters("rt_pppp", 750, kalm)
    direct = (
        "Direct light in one pass on for ray tracing's lamps and sun: our passes 750, skipped 0; "
        "game draws skipped: local lights 29250, local projections 750, sun 750; "
        "our scene judged after them 0 times, before them 750 in all."
    )
    shared = (
        kalm.replace("sun draws 750, our passes 750", "sun draws 0, our passes 0").replace(
            "shadowed draws 750, Tier 1 passes 750, Tier 2 passes 15000",
            "shadowed draws 0, Tier 1 passes 0, Tier 2 passes 0",
        )
        + direct
    )
    modes.verify_counters("rt_pppp", 750, shared)
    totals = check_lighting_session.check_session(shared, flight=True, mode="rt")
    assert totals["direct"] == 750 and totals["lamps"] == 29250 and totals["sun"] == 0
    for bad in (
        shared.replace("sun 750;", "sun 749;"),
        shared.replace("lights 29250", "lights 29249"),
        shared.replace("projections 750", "projections 749"),
        shared.replace("after them 0", "after them 1"),
        shared.replace("sun draws 0", "sun draws 750"),
        shared.replace("on for ray tracing's lamps and sun", "on"),
        shared + direct,
    ):
        with np.testing.assert_raises(ValueError):
            modes.verify_counters("rt_pppp", 750, bad)
    modes.verify_counters("rt_pqqx", 750, kalm)  # (with the AO switched off the same)
    for bad in (
        kalm.replace(check_lighting_session.AO_BESIDE, "ours"),
        kalm.replace("them 750, our passes 0", "them 750, our passes 1"),
        kalm.replace("together 750", "together 0"),
        kalm.replace(f"Tier 2 passes {750 * modes.UNSHADOWED_LAMPS}", "Tier 2 passes 0"),
    ):
        try:
            modes.verify_counters("rt_pqqx", 750, bad)
        except ValueError:
            continue
        raise AssertionError("A renderer pass did not respect the selected controls")
    try:
        check_lighting_session.check_session(current.replace("together 750", "together 749"), flight=True, mode="rt")
    except ValueError as exc:
        assert "joint RT dispatches" in str(exc)
    else:
        raise AssertionError("missed joint dispatch")
    assert (data["meshlet_placed"], data["meshlet_built"], data["meshlet_misses"]) == (9012, 3, 63)
    for original, changed in (
        ("0 invalid", "1 invalid"),
        ("0 views over", "2 views over"),
        ("allocation 0", "allocation 1"),
        ("mixed views 0", "mixed views 1"),
    ):
        try:
            check_lighting_session.check_session(current.replace(original, changed), flight=True, mode="rt")
        except ValueError:
            continue
        raise AssertionError(changed)
    room = rt.replace(
        "The sky 4100 4600 6400 nits (by the sun)",
        "The sky 4.2e+03 4.9e+03 7.35e+03 nits (no sun, and none seen yet)",
    )
    assert check_lighting_session.check_session(room, mode="rt")["room_windows"] == 1
    clouds = rt.replace("(by the sun)", "(by the clouds before the sun), the picture's 4.9e+03")
    assert check_lighting_session.check_session(clouds, mode="rt")["sky_windows"] == 1
    earlier = rt.replace(
        "nits (by the sun)", "nits, updated 34 times (over the window 4100-4101, 4600-4601, 6400-6401)"
    )
    assert check_lighting_session.check_session(earlier, mode="rt")["sky_windows"] == 1
    for invalid in (earlier.replace("updated 34", "updated 0"), rt.replace("(by the sun)", "(unknown)")):
        try:
            check_lighting_session.check_session(invalid, mode="rt")
        except ValueError as error:
            assert "no line on the sky" in str(error)
        else:
            raise AssertionError("unverified sky lighting")
    pt = rt.replace("RR per-pixel indirect", "PathIndirect (Software-SER 3-pass)").replace("our rays 750", "our rays 0")
    for label in ("Sun shadows", "Local shadows", "AO"):
        pt = pt.replace(label + " ours", label + " the game's")
    pt += (
        "PathTraced direct light (stage 7) on: our passes 750, skipped 0; game draws skipped: local lights 1484, "
        "local projections 775, sun 750."
    )
    pt += " RT GI and reflections sampled together 0 times.\n"
    totals = check_lighting_session.check_session(pt, flight=True, mode="pt")
    assert (totals["direct"], totals["lamps"], totals["reflections"]) == (750, 1484, 750)
    new_pt = pt.replace("PathTraced direct light (stage 7)", "Direct light in one pass").replace(
        "sun 750.", "sun 750; our scene judged after them 0 times."
    )
    assert check_lighting_session.check_session(new_pt, flight=True, mode="pt")["direct"] == 750
    with np.testing.assert_raises(ValueError):
        check_lighting_session.check_session(new_pt.replace("after them 0", "after them 1"), flight=True, mode="pt")
    for old, new in (
        ("(by the sun)", "(unknown)"),
        ("0 skipped", "1 skipped"),
        ("0 lists over capacity", "1 lists over capacity"),
        ("not finite 0", "not finite 2"),
        ("together 0", "together 750"),
        ("sun 750", "sun 749"),
        ("our rays 0", "our rays 1"),
        ("draws 751", "draws 752"),
        ("clones 3", "clones 1"),
        ("refused 0", "refused 1"),
        ("Pipelines: known", "missing"),
        ("AO the game's", "AO ours"),
        ("PathIndirect", "RR per-pixel indirect"),
        ("SSR texture 750", "SSR texture 749"),
    ):
        try:
            check_lighting_session.check_session(pt.replace(old, new), flight=True, mode="pt")
        except ValueError:
            continue
        raise AssertionError((old, new))
    for old, new in (
        ("12:00:07:680", "12:00:08:680"),
        ("evaluations: packed ", "evaluations: packed 9"),
        ("packed 2805", "packed 2804"),
        ("RGBA16F 3", "RGBA16F 2"),
        ("RGBA16F 3. DLSS fallbacks since start: 926", "RGBA16F 3. DLSS fallbacks since start: 927"),
        ("skipped 0", "skipped 1"),
        ("dropped 0", "dropped 1"),
        ("Tier 1 passes 80", "Tier 1 passes 79"),
        ("our passes 750", "our passes 749"),
        ("first readers after them 750", "first readers after them 749"),
        ("guides made 710", "guides made 709"),
        ("750 frames", "751 frames"),
        ("7200 evaluations", "0 evaluations"),
        ("Stale decodes", "unrecognized"),
        ("Ray Tracing:", "Ray tracing: OFF"),
        ("Stale decodes", "Ray Tracing: Lighting: game lighting. Stale decodes"),
        ("800 frames", "no colour before transparency (wrong format)"),
    ):
        try:
            check_lighting_session.check_session(scene.replace(old, new), flight=True)
        except ValueError:
            continue
        raise AssertionError((old, new))


if __name__ == "__main__":
    test_lighting_session()
    print("Lighting checks passed")
