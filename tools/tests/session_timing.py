"""Offline timing checks run by test_session_tools.py."""

import contextlib
import io
import json
import os
import sys
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_lighting_session
import check_place
import compare_film


def test_flight_fps(root):

    folder = Path(root) / "measured"
    folder.mkdir()
    with (
        patch.object(compare_film.perf, "qpc", return_value=11000),
        patch.object(compare_film.perf, "qpc_frequency", return_value=1000),
        patch.object(compare_film._winapi, "CreatePipe", side_effect=AssertionError("unfilmed")),
        patch.object(compare_film.subprocess, "run") as run,
    ):
        run.return_value.returncode = 0
        assert compare_film.film(folder, 10, 0)
        assert run.call_count == 1 and run.call_args.kwargs["timeout"] == 40

    with patch.object(compare_film.perf, "monitor_on", return_value=False), patch.object(check_place, "replay") as play:
        try:
            compare_film.record(None)
        except SystemExit as why:
            assert str(why) == compare_film.perf.NO_MONITOR
        else:
            raise AssertionError("Started a flight with no monitor")
        play.assert_not_called()

    assert compare_film.PARTY_STEPS[0] == (4, ("down*2", "enter"))
    assert compare_film.PARTY_STEPS[1:] == tuple((t, ("e",)) for t in (10, 15, 20, 25, 30, 35))
    with (
        patch.object(sys, "argv", ["compare_film.py", "record", str(folder), "pt", "party", "--seconds", "39"]),
        patch.object(compare_film.perf, "monitor_on", return_value=True),
        patch.object(check_place, "replay") as play,
    ):
        try:
            compare_film.main()
        except ValueError as why:
            assert "40 seconds" in str(why)
        else:
            raise AssertionError("Started a partial party film")
        play.assert_not_called()

    for command in (
        ["record", str(folder), "pt", "14"],
        ["record", str(folder), "pt", "party", "--seconds", "40", "--gain", "2"],
        ["hold", str(folder), "14", "3", "0.1", "--light", "lit:gi=1"],
    ):
        for extra in ([], ["--addon", "trial.addon64"]):
            argv = ["compare_film.py", *command, "--ini", "LampLog=3", *extra]
            with (
                patch.object(sys, "argv", argv),
                patch.object(compare_film.perf, "monitor_on", return_value=True),
                patch.object(check_place, "replay", return_value=True) as play,
                patch.object(compare_film, "stills", return_value=["lit"]),
            ):
                assert compare_film.main() == 0
                assert play.call_args.kwargs["addon"] == (Path("trial.addon64") if extra else None)
                assert play.call_args.args[3]["LampLog"] == "3"
                if "party" in command:
                    assert play.call_args.args[1] == compare_film.chapter_tour.SAVE

    path = folder / "presents.csv"
    header = "TimeInQPC,MsBetweenPresents,SwapChainAddress,PresentMode,MsGPUBusy,MsCPUBusy\n"
    rows = [f"{i + 11000},25,primary,Hardware: Independent Flip,18,16\n" for i in range(0, 10000, 25)]

    def report(data, span=("3", "8")):
        path.write_text(header + "".join(data))
        argv = ["compare_film.py", "fps", str(folder), *span, "--check"]
        with patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()) as out:
            try:
                assert compare_film.main() == 0
            except SystemExit as why:
                assert "no timing to report" in str(why) and not out.getvalue(), why
                return ""
        return out.getvalue()

    assert "40.0 fps (200 frames in 5.0 s)" in report(rows)
    assert "40.0 fps (320 frames in 8.0 s)" in report(rows, ("0", "8"))
    for bad in (
        [],
        rows[:310],  # monitor switched off
        rows[121:],  # PresentMon started late
        rows[:120] + rows[121:],  # first measured frame missing
        rows[:150] + rows[151:],
        rows[:150] + rows[149:],
        [*rows[:150], rows[150].replace("Independent Flip", "Copy"), *rows[151:]],
        [*rows[:150], rows[150].replace("primary", "other"), *rows[151:]],
        [*rows[:150], rows[150].replace(",16", ",NA"), *rows[151:]],
    ):
        assert not report(bad)


def test_cpu_hitches(root):
    """A sample on a present must count just once, including in a watched thread's budget."""
    from cpu_tools import cpu_hitches as cpu

    prefix = os.path.join(root, "hitches")
    modules = Path(prefix + "_modules.tsv")
    header = "index\tbase\tsize\tsystem\tpath\n"
    rows = "7\t0\t99d9000\t0\tFF7Rebirth_.EXE\n9\t0\t99d9000\t0\tff7rebirth_.dll\n"
    modules.write_text(header + rows, encoding="utf-8")
    labels = cpu.Labels(prefix, cpu.load_modules(prefix), {})
    assert labels.of("7:cf232a") == "SQEX_KBD_Component tick"
    assert labels.of("9:cf232a") == "ff7rebirth_!cf232a"
    modules.write_text(header + rows.replace("99d9000", "123"), encoding="utf-8")
    assert cpu.Labels(prefix, cpu.load_modules(prefix), {}).of("7:cf232a") == "cf232a"
    samples = [
        (100, "2", 1.0, ["7:cf232a"]),
        (101, "2", 1.0, ["9:cf232a"]),
        (102, "2", 0.5, ["7:a26dc6", "7:7f5d7a", "7:cf232a", "7:cf232a"]),
        (110, "3", 0.0, ["7:cf232a"]),
        (110, "2", 1.0, ["7:7f5d7a", "7:cf232a"]),
        (111, "2", 1.0, ["7:cf232a"]),
    ]
    times = [s[0] for s in samples]
    frame = (100, 110, 10)
    assert list(cpu.sample_indices(frame, times)) == [1, 2, 3, 4]
    assert list(cpu.sample_indices((110, 111, 1), times)) == [5]
    totals = cpu.budget([frame], samples, times, 1.0, {"2", "3"}, {}, labels)
    assert sum(totals.values()) == 4
    matches = list(cpu.under(frame, samples, times, {f"{i}:cf232a" for i in labels.game}))
    assert len(matches) == 3 and matches[0] == (102, "2", 0.5, ["7:a26dc6", "7:7f5d7a"])
    with contextlib.redirect_stdout(io.StringIO()) as out:
        cpu.print_under(frame, matches, 1000, labels, "cf232a", 3)
    assert "3 samples on 2 threads, first/last at 2.00/10.00 ms" in out.getvalue()
    assert "2x KBD direct step" in out.getvalue() and "1x (the frame itself)" in out.getvalue()


def test_flight_hitches(root):
    import numpy as np
    from measurements import flight_hitches as fh

    # Launch timing pushed the cut into what a fixed window would call the upload stall.
    # The first simulation peak is absent. The GPU burst still aligns the run.
    at = np.array([6.25, 22.33, 22.58, 32.44, 32.75, 33.07, 62.42, 85.09])
    ms = np.array([8.0, 36.0, 25.0, 10.0, 23.0, 64.0, 21.0, 24.0])
    gpu = np.array([6.0, 8.0, 20.0, 7.0, 16.0, 7.0, 19.0, 18.0])
    anchor, peaks = fh.locate(at, ms, gpu, 90)
    assert anchor == 2 and peaks == {5.93: 0, 32.43: 4, 32.75: 5, 62.10: 6, 84.77: 7}
    assert fh.locate(at[:6], ms[:6], gpu[:6], 45)[1] == {5.93: 0, 32.43: 4, 32.75: 5}
    for bad_at, bad_gpu, problem in (
        (at, gpu * 0.5, "found 0"),
        (at, gpu * 3, "found 2"),
        (at[:5], gpu[:5], "no presents near 32.75"),
    ):
        try:
            fh.locate(bad_at, ms[: len(bad_at)], bad_gpu, 45)
        except ValueError as error:
            assert problem in str(error), error
        else:
            raise AssertionError(f"expected timing rejection for {problem}")

    # Opening measurements cover both sides of the fade. A slower frame elsewhere must not win.
    folder = Path(root) / "flight_opening"
    folder.mkdir()
    (folder / "film.csv").write_text("# unfilmed, counter 1000 a second\nframe,tick,present\n0,42,0\n")
    times = np.array([8.79, 9.96, 10.13, 11.21])
    lengths = np.array([70.0, 34.0, 43.0, 60.0])
    busy = np.array([23.0, 25.0, 24.0, 27.0])
    rows = [{"MsCPUBusy": str(t)} for t in (69, 33, 42, 59)]
    with patch.object(fh.bench_lighting, "checked_presents", return_value=(times, lengths, busy, rows)) as read:
        result = fh.opening(folder)
        read.assert_called_once_with(folder / "presents.csv", 42, 1000, 3, 30)
        assert "Peak at 10.130 s, frame 43.00 ms, GPU busy 24.00 ms, CPU busy 42.00 ms" in result
        rows[2]["MsCPUBusy"] = "nan"
        for reason in ("missing CPU", "unfilmed"):
            try:
                fh.opening(folder)
            except ValueError as error:
                assert reason in str(error), error
            else:
                raise AssertionError(f"expected rejection for {reason}")
            (folder / "film.csv").write_text("# 3840 x 2160, 60.000 fps, counter 1000 a second\n")


def test_frame_delivery():
    from measurements import frame_delivery as fd

    # One second of counters per report. The window crosses midnight.
    log = "".join(f"00:00:{t:02}:000 | INFO | Ray Tracing: 50 frames in 1.0 s. Per frame: example\n"
                  for t in range(12))
    log = "23:59:59:000 | INFO | Ray Tracing: 500 frames in 1.0 s. Per frame: earlier\n" + log
    log += "00:00:01:000 | INFO | Shown 100.0 fps, rendered 50.0 fps, 2 per rendered frame (counted)\n"
    trace = [dict(ProcessID="1", SwapChainAddress="a", TimeInQPC=str(t), PresentMode="Independent Flip",
                  AllowsTearing="0", MsBetweenDisplayChange="10", MsUntilDisplayed="2")
             for t in range(0, 16000, 10)]

    def rates(text, rows):
        return fd.measure(text, rows, tick=0, freq=1000, wall=86396, seconds=16)

    summary = rates(log, trace)
    assert summary["rendered_fps"] == 50 and summary["displayed_fps"] == 100
    assert summary["rendered"] == 500 and summary["changes_per_render"] == 2
    assert summary["sampled_ratios"] == [2]
    skipped = [dict(row, MsBetweenDisplayChange="20" if i % 2 else "NA") for i, row in enumerate(trace)]
    summary = rates(log, skipped)
    assert summary["presents_fps"] == 100 and summary["displayed_fps"] == 50
    # A trace hole can appear as one very long display event. Total
    # duration still matches even though two seconds of presents are gone.
    bridged = [*trace[:500], dict(trace[700], MsBetweenDisplayChange="2010"), *trace[701:]]
    for text, rows in [(log.replace("00:00:03:000", "missing"), trace), (log, trace[:300]), (log, bridged),
                       (log, trace[:500] + trace[700:]), (log, trace + trace[-1:]),
                       (log, [dict(trace[0], ProcessID="2"), *trace[1:]])]:
        try:
            rates(text, rows)
        except ValueError:
            continue
        raise AssertionError("Accepted incomplete frame delivery data")


def test_flight_table(root):
    from measurements import flight_table as ft

    log = "Width = 3840, Height = 2160\nreads the add-on's limit\n"
    base = log + "".join(f"[FF7 Rebirth Mods] {part} is off (Load=0 in its section).\n" for part in ft.OFF)
    assert ft.check_profile(base, "base") is None

    def lighting(mode):
        return (
            log + f"Ray Tracing: Loaded, built from commit abc1234; settings; {ft.PROFILES[mode]}, more\n"
            "slDLSSGSetOptions frame=1 inVer=3->3 mode=0 numGen=1\n"
            "Ray Reconstruction: feature for 1920x1080 -> 3840x2160, quality mode 0\n"
        )

    game_log = "Ray Reconstruction on.\n" + lighting("game").replace(
        "Ray Reconstruction: feature", "Ray Reconstruction off: SR"
    )
    assert ft.check_profile(game_log, "game") == "abc1234"
    with patch.object(check_lighting_session, "check_session") as check:
        for mode in ("default", "defaultq", "pt", "rt", "ptq", "rtq"):
            text = lighting(mode)
            assert ft.check_profile(text, mode) == "abc1234"
            check.assert_called_with(text, flight=True, mode=mode.removesuffix("q"), quality=mode.endswith("q"))

    def rejects(fn, reason):
        try:
            fn()
        except ValueError as error:
            assert reason in str(error), error
        else:
            raise AssertionError(f"expected rejection for {reason}")

    # A local build must remain visibly separate from the public table.
    working = game_log.replace("abc1234;", "abc1234+;")
    rejects(lambda: ft.check_profile(working, "game"), "clean build")
    assert ft.check_profile(working, "game", working_copy=True) == "abc1234+"
    rejects(lambda: ft.table(Path(root), working_copy=True), "requires an archive")
    folder = Path(root) / "archived"
    folder.mkdir()
    archive = folder / "test.zip"
    with zipfile.ZipFile(archive, "w") as package:
        package.writestr("FF7RebirthMods.addon64", "stub")
        package.writestr("FF7RebirthMods/INSTALL.txt", "test")
    rejects(lambda: ft.table(folder, True, archive=archive, working_copy=True), "cannot verify release docs")
    candidate = ft.Candidate.from_zip(archive)
    repacked = folder / "repacked.zip"
    source = folder / "guide.txt"
    source.write_text("Shadows and AO   76.5   39.5\n", encoding="utf-8")
    rates = {"default": (76.5, 39.5)}
    rejects(lambda: ft.table(folder, packaged_guide=repacked), "requires an archive")

    def pack(binary):
        with zipfile.ZipFile(repacked, "w") as package:
            package.writestr("FF7RebirthMods.addon64", binary)
            package.writestr("FF7RebirthMods/INSTALL.txt", source.read_bytes())

    pack("stub")
    digest = ft.Candidate.from_zip(repacked).package
    note = repacked.with_suffix(".md")
    note.write_text("stale", encoding="utf-8")
    rejects(lambda: ft.packaged_rates(archive, repacked, rates, source), "companion notes")
    note.write_text(f"{digest}\n{candidate.binary}\n~~~text\n{source.read_text().rstrip()}\n~~~\n", encoding="utf-8")
    assert ft.packaged_rates(archive, repacked, rates, source) == digest
    rejects(lambda: ft.packaged_rates(archive, repacked, {"default": (76.6, 39.5)}, source), "expected one row")
    pack("changed")
    rejects(lambda: ft.packaged_rates(archive, repacked, rates, source), "outside INSTALL.txt")
    pack("stub")
    source.write_text("stale", encoding="utf-8")
    rejects(lambda: ft.packaged_rates(archive, repacked, rates, source), "differs from the source")
    graphics = "b" * 64
    console = f"temporary graphics profile {graphics[:16]}\nRestored installed add-on"
    trial = dict(
        package=candidate.package, binary=candidate.binary, mode="game", profile=graphics, restored=True, code=0
    )
    ini = "".join(
        f"[{part}]\nLoad=1\n"
        + ({"FrameLimit": "Limit=237\nDynamicFG=0\n", "NpcMotion": "SuperResolutionPreset=0\n"}.get(part, ""))
        for part in compare_film.PARTS
    )
    (folder / "trial.json").write_text(json.dumps(trial))
    (folder / "session.ini").write_text(ini)
    candidate.verify(folder, "same", console)
    rejects(lambda: ft.Candidate.from_zip(archive).verify(folder, "game", console), "wrong Super Resolution")
    for change, reason in (
        (dict(binary="0" * 64), "digest"),
        (dict(restored=False), "restoration"),
        (dict(mode="pt"), "mode mismatch"),
        (dict(profile="c" * 64), "graphics profile"),
    ):
        (folder / "trial.json").write_text(json.dumps(trial | change))
        rejects(lambda: candidate.verify(folder, "same", console), reason)
    (folder / "trial.json").write_text(json.dumps(trial))
    (folder / "session.ini").write_text(ini.replace("Limit=237", "Limit=60"))
    rejects(lambda: candidate.verify(folder, "same", console), "settings changed")
    rejects(lambda: ft.Candidate.from_zip(archive).verify(folder, "same", console), "237 FPS")
    schedule = [("abc1234", tick, (60, 30, 12)) for i in range(9) for tick in (i, 17 - i, 18 + (i + 1) % 9)]
    with patch.object(ft, "read_run", side_effect=schedule) as read:
        checked = ft.table(folder, archive=archive)
        assert read.call_count == 27 and "same |" in checked and candidate.binary in checked
        assert all(c.kwargs["verify_rr"] for c in read.call_args_list)

    session = "ch12_bronco_start.sav in as a test slot\n10:00:00 rt-quality flight\nrtq_2: done in 215 s\n"
    ft.check_session_log(session, "rtq", "rtq_2")
    for action in ("staged as", "using existing"):
        current = session.replace("in as a test slot", f"{action} ff7rebirth028.sav, row -1")
        ft.check_session_log(current, "rtq", "rtq_2")
        quality = current.replace("rt-quality", "default-quality").replace("rtq_2", "defaultq_3")
        ft.check_session_log(quality, "defaultq", "defaultq_3")
        rejects(lambda log=quality: ft.check_session_log(log, "default", "defaultq_3"), "wrong save")
    rejects(lambda: ft.check_session_log("old_" + session, "rtq", "rtq_2"), "wrong save")
    rejects(lambda: ft.check_session_log(session.replace("in as", "missing"), "rtq", "rtq_2"), "wrong save")
    rejects(lambda: ft.check_session_log(session, "ptq", "rtq_2"), "wrong save")
    rejects(lambda: ft.check_session_log(session.replace("done", "failed"), "rtq", "rtq_2"), "restore")
    rejects(lambda: ft.check_profile(base.replace("NPC Motion", "Wrong"), "base"), "only Frame Limit")
    rejects(lambda: ft.check_profile(lighting("pt") + "Check image written: check_125.bin", "pt"), "DumpFolder")
    rejects(lambda: ft.check_profile(lighting("ptq"), "pt"), "Path tracing, Performance")
    rejects(lambda: ft.check_profile(lighting("rt").replace("mode=0", "mode=1"), "rt"), "frame generation")
    rejects(lambda: ft.check_profile(game_log + "Ray Reconstruction on.", "game"), "Super Resolution")
    rejects(lambda: ft.check_profile(lighting("rtq").replace("abc1234", "abc1234+"), "rtq"), "clean build")
    rejects(lambda: ft.check_profile(lighting("pt"), "pt"), "soft-edge guide")

    # A preset request alone cannot tell which RR DLL was in use. Require both views to be created.
    rr = (
        "Ray Reconstruction: feature for 1920x1080 -> 3840x2160, quality mode 0, flags 0xB, "
        "preset F asked (Auto, SDK 310.9.16 default) (the game recreated its DLSS): created\n"
        "Ray Reconstruction: running from X:\\test (x86)\\nvngx_dlssd.dll (310.9.16.0)\n"
        "Ray Reconstruction: a second feature for 1920x1080 -> 3840x2160, quality mode 0, flags 0xB, "
        "preset F asked (Auto, SDK 310.9.16 default), for the views a camera cut keeps: created\n"
    )
    ft.check_rr_setup(rr)
    for bad, reason in (
        (rr.replace("310.9.16.0", "310.3.0.0"), "runtime"),
        (rr.replace("310.9.16.0)", "310.9.16.0); nvngx_dlssd.dll (version unknown)"), "runtime"),
        (rr.replace("running from", "other"), "library report"),
        (rr.replace("preset F", "preset D", 1), "Auto requesting F"),
        (rr.replace("Auto, SDK 310.9.16 default", "RayReconstructionPreset"), "Auto requesting F"),
        (rr.replace("keeps: created", "keeps: creation failed"), "creation"),
        (rr.split("a second feature")[0], "both RR views"),
        (rr + "Ray Reconstruction: no second feature (low memory)", "one view"),
    ):
        rejects(lambda bad=bad: ft.check_rr_setup(bad), reason)

    # read_run is called by mode, first then second. The second tour visits the modes in reverse.
    clocks = [tick for i in range(7) for tick in (i, 13 - i)]
    runs = [(None if i < 2 else "abc1234", clocks[i], (60 + i, 30 + i, 12)) for i in range(14)]
    with patch.object(ft, "read_run", side_effect=runs) as read:
        report = ft.table(Path(root))
        assert read.call_count == 14 and "base | 60.0 / 61.0 | 60.5 | 30.0 / 31.0 | 30.5 | 12.00" in report
    with patch.object(ft, "read_run", side_effect=[*runs[:-1], runs[0]]):
        rejects(lambda: ft.table(Path(root)), "duplicate run")
    with patch.object(ft, "read_run", side_effect=[*runs[:-1], ("def1234", clocks[-1], runs[-1][2])]):
        rejects(lambda: ft.table(Path(root)), "different builds")
    wrong = runs.copy()
    wrong[3], wrong[5] = wrong[5], wrong[3]
    with patch.object(ft, "read_run", side_effect=wrong):
        rejects(lambda: ft.table(Path(root)), "reverse order")
    with patch.object(ft, "read_run", side_effect=[*runs[:-1], (runs[-1][0], -1, runs[-1][2])]):
        rejects(lambda: ft.table(Path(root)), "complete first pass")

    # The third tour can start at a different scene in the cycle. Keep the original order checks.
    rejects(lambda: ft.table(Path(root), passes=1), "at least")
    three = [
        (None if mode == "base" else "abc1234", tick, (60 + j, 30 + j, 12))
        for i, mode in enumerate(ft.PROFILES)
        for j, tick in enumerate((i, 15 - i, 16 + (i + 4) % 8))
    ]
    with patch.object(ft, "read_run", side_effect=three) as read:
        text = ft.table(Path(root), passes=3, shadows_quality=True)
        assert read.call_count == 24 and "defaultq | 60.0 / 61.0 / 62.0 | 61.0 | 30.0 / 31.0 / 32.0 | 31.0" in text
        assert {c.args[0].name for c in read.call_args_list if c.args[1] == "pt"} == {"pt", "pt_2", "pt_3"}
    early = three.copy()
    early[2] = None, -1, three[2][2]
    with patch.object(ft, "read_run", side_effect=early):
        rejects(lambda: ft.table(Path(root), passes=3, shadows_quality=True), "pass 3")
    earlier = [(build, tick - 30, stats) for build, tick, stats in three]
    with patch.object(ft, "read_run", side_effect=three + earlier):
        text = ft.table(Path(root), passes=3, shadows_quality=True, against=Path(root) / "older")
        assert "defaultq | +0.00 / +0.00 / +0.00 |" in text
    earlier[2], earlier[5] = earlier[5], earlier[2]
    with patch.object(ft, "read_run", side_effect=three + earlier):
        rejects(
            lambda: ft.table(Path(root), passes=3, shadows_quality=True, against=Path(root) / "older"),
            "different flight order",
        )

    # Compare passes separately, preserving opposite changes even if their mean is zero.
    older = [
        ("def1234" if build else None, tick + 20, (fps + (1 if i % 2 else -1), low - 2, busy + 0.5))
        for i, (build, tick, (fps, low, busy)) in enumerate(runs)
    ]
    with patch.object(ft, "read_run", side_effect=runs + older) as read:
        text = ft.table(Path(root), verify_rr=True, against=Path(root) / "old")
        assert read.call_count == 28 and all(c.kwargs["verify_rr"] for c in read.call_args_list)
        assert "Change from def1234 to abc1234" in text
        assert "base | +1.00 / -1.00 | +0.00 | +2.00 | -0.50 |" in text
    with patch.object(ft, "read_run", side_effect=runs + runs):
        rejects(lambda: ft.table(Path(root), against=Path(root)), "share a run")
    older[2:6] = older[4:6] + older[2:4]
    with patch.object(ft, "read_run", side_effect=runs + older):
        rejects(lambda: ft.table(Path(root), against=Path(root)), "different flight order")

    values = {"ptq": (47.04, 23.87)}

    def check_row(row):
        ft.check_rates("test", row, values)
        rejects(lambda: ft.check_rates("test", row.replace("23.9", "24.0"), values), "one row")
        rejects(lambda: ft.check_rates("test", row.replace("Quality", "Performance"), values), "one row")
        rejects(lambda: ft.check_rates("test", row + "\n" + row, values), "one row")

    check_row("| Path tracing, Quality | 47.0 | 23.9 |")
    check_row("  Path tracing, Quality       47.0    23.9")
    ft.check_rates(
        "test",
        "| Shadows and AO | 76.5 | 39.5 |\n| Path tracing, Performance (default) | 53.8 | 28.8 |",
        {"default": (76.5, 39.5), "pt": (53.8, 28.8)},
    )
