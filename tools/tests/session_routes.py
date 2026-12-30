"""Offline routes checks run by test_session_tools.py."""

import contextlib
import io
import json
import os
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_cabin
import check_place
import compare_film
import drive
import frame_spikes
import game
import route_ab
from measurements import mesh_transfers as mt


def test_swap(root):
    os.makedirs(root)
    route_ab.GAME_ROOT = os.path.join(root, "game")
    addon = os.path.join(route_ab.GAME_ROOT, route_ab.ADDON)
    os.makedirs(os.path.dirname(addon))
    open(addon, "wb").write(b"installed build")
    other = os.path.join(root, "old.addon64")
    open(other, "wb").write(b"the build before")
    name, changes = route_ab.parse_arm(f"old:addon={other}")
    assert name == "old" and changes == [("swap", route_ab.ADDON, os.path.abspath(other))], changes
    assert route_ab.parse_arm("game:toggles=enabled=0,pt_debug=64") == ("game", [("toggles", "enabled=0,pt_debug=64")])

    def run_dir(number):
        path = os.path.join(root, f"run{number}")
        os.makedirs(path)
        return path

    def installed():
        return open(addon, "rb").read() == b"installed build" and not os.path.exists(addon + route_ab.OFF)

    # Made and undone.
    run = run_dir(1)
    made = route_ab.Changes(changes, run)
    made.apply()
    assert open(addon, "rb").read() == b"the build before"
    assert open(addon + route_ab.OFF, "rb").read() == b"installed build"
    assert os.path.exists(os.path.join(run, route_ab.RECORD))
    assert made.undo() == [] and installed() and not os.path.exists(os.path.join(run, route_ab.RECORD))
    # A killed batch: the run's record alone brings the installed build back.
    run = run_dir(2)
    route_ab.Changes(changes, run).apply()
    again = route_ab.Changes([], run)
    assert again.renamed == [addon] and again.swapped == {addon: route_ab.digest(other)}
    assert again.undo() == [] and installed()
    # The build in the game was built anew before the run ended: undone all the same.
    made = route_ab.Changes(changes, run_dir(8))
    made.apply()
    open(other, "wb").write(b"a newer build")
    assert made.undo() == [] and installed()
    open(other, "wb").write(b"the build before")
    # A second swap over a standing one is refused, and nothing is lost.
    first = route_ab.Changes(changes, run_dir(3))
    first.apply()
    try:
        route_ab.Changes(changes, run_dir(4)).apply()
        raise AssertionError("a second swap over a standing one was not refused")
    except RuntimeError as error:
        assert "is there already" in str(error)
    assert first.undo() == [] and installed()
    # Something else wrote the add-on meanwhile (an install): both files are left, and said.
    made = route_ab.Changes(changes, run_dir(5))
    made.apply()
    open(addon, "wb").write(b"a third build")
    said = made.undo()
    assert len(said) == 1 and "DIFFER" in said[0], said
    assert (
        open(addon, "rb").read() == b"a third build" and open(addon + route_ab.OFF, "rb").read() == b"installed build"
    )
    os.remove(addon)
    os.rename(addon + route_ab.OFF, addon)
    # A record of the form before addon=FILE (a list of the renamed paths) is still read.
    run = run_dir(6)
    os.rename(addon, addon + route_ab.OFF)
    json.dump([addon], open(os.path.join(run, route_ab.RECORD), "w"))
    legacy = route_ab.Changes([], run)
    assert legacy.renamed == [addon] and legacy.swapped == {}
    assert legacy.undo() == [] and installed()
    # off=PATH as ever.
    made = route_ab.Changes([("off", route_ab.ADDON)], run_dir(7))
    made.apply()
    assert not os.path.exists(addon) and os.path.exists(addon + route_ab.OFF)
    assert made.undo() == [] and installed()


def test_fresh(root):
    os.makedirs(root)
    route_ab.GAME_ROOT = os.path.join(root, "game")
    name, changes = route_ab.parse_arm("fresh:noanswers")
    assert name == "fresh" and changes == [("fresh", "End/Binaries/Win64/FF7RebirthMods/cache/shader-answers.bin")]
    kept = os.path.join(route_ab.GAME_ROOT, changes[0][1])
    os.makedirs(os.path.dirname(kept))

    def run_dir(number):
        path = os.path.join(root, f"run{number}")
        os.makedirs(path)
        return path

    def as_kept():
        return open(kept, "rb").read() == b"kept answers" and not os.path.exists(kept + route_ab.OFF)

    # The kept file away for the run; the run's own deleted after it, the kept one back.
    open(kept, "wb").write(b"kept answers")
    run = run_dir(1)
    made = route_ab.Changes(changes, run)
    made.apply()
    assert not os.path.exists(kept) and open(kept + route_ab.OFF, "rb").read() == b"kept answers"
    open(kept, "wb").write(b"the run's answers")
    assert made.undo() == [] and as_kept() and not os.path.exists(os.path.join(run, route_ab.RECORD))
    # A killed batch: the run's record alone deletes the run's file and brings the kept one back.
    run = run_dir(2)
    route_ab.Changes(changes, run).apply()
    open(kept, "wb").write(b"the run's answers")
    again = route_ab.Changes([], run)
    assert again.fresh == [kept] and again.renamed == [kept], (again.fresh, again.renamed)
    assert again.undo() == [] and as_kept()
    # No kept file: nothing renamed, and the run's own deleted after it, by the record too.
    os.remove(kept)
    for number, killed in ((3, False), (4, True)):
        run = run_dir(number)
        made = route_ab.Changes(changes, run)
        made.apply()
        assert made.renamed == [] and os.path.exists(os.path.join(run, route_ab.RECORD))
        open(kept, "wb").write(b"the run's answers")
        if killed:
            made = route_ab.Changes([], run)
            assert made.fresh == [kept] and made.renamed == []
        assert made.undo() == [] and not os.path.exists(kept) and not os.path.exists(kept + route_ab.OFF)


def test_report_by_log(root):
    """Two runs with a route and no PresentMon file: listed by their logs' Frame spikes lines."""
    out = os.path.join(root, "ab")
    line = frame_spikes.sample()  # 3 of 3 presents late, 37 ms over, the slowest 39.3, the mean 17.52
    for run, lines in (("new-1", [line]), ("new-2", [line, line.replace("3 of 3", "1 of 9").replace("39.3", "50.1")])):
        os.makedirs(os.path.join(out, run))
        json.dump({"steps": [{"qpc": [0, 10]}], "qpc_frequency": 10}, open(os.path.join(out, run, "route.json"), "w"))
        open(os.path.join(out, run, "reshade.log"), "w", encoding="utf-8").write(
            "".join(
                f"18:33:5{i}:000 [01234] | INFO  | [FF7 Rebirth Ray Tracing] {text}\n" for i, text in enumerate(lines)
            )
        )
    assert route_ab.log_measures(os.path.join(out, "new-1")) == {
        "presents": 3, "mean": 17.52, "late": 3, "late ms": 37.0, "slowest": 39.3,
    }  # fmt: skip
    two = route_ab.log_measures(os.path.join(out, "new-2"))
    assert two is not None and (two["presents"], two["late"], two["late ms"], two["slowest"]) == (12, 4, 74.0, 50.1), (
        two
    )
    os.makedirs(os.path.join(out, "new-3"))  # a run that never reached its route: no route.json, not listed
    printed = io.StringIO()
    with contextlib.redirect_stdout(printed):
        route_ab.report(out, ["new"])
    text = printed.getvalue()
    assert "PresentMon recorded nothing of these runs" in text and "new-1" in text and "new-2" in text, text
    assert "new mean" in text and "new-3" not in text and "median" not in text, text


def test_steps():
    """A session's steps are read before the game starts: what each needs, and what cannot be."""
    # Repeated --ini groups used to discard the requested FG settings.
    settings = ["FrameLimit/DynamicFG=0", "FrameLimit/Limit=0", "LogSeconds=1"]
    with patch.object(drive, "open_session", return_value=True) as opening:
        args = ["open", "capture", "pt", "--save", "test.sav", "--ini", *settings[:2], "--ini", settings[2]]
        assert drive.main(args) == 0
        assert opening.call_args.args[0].ini == settings
    done = []
    with (
        patch.object(drive, "hold", lambda *a: done.append(("hold", *a))),
        patch.object(drive, "turn", lambda *a: done.append(("turn", *a))),
        patch.object(drive, "press", lambda *a: done.append(("press", *a))),
        patch.object(drive, "capture", lambda *a: done.append(("film", *a))),
    ):
        steps = ["hold=wd,3", "turn=-2,60", "f2*2", "film=a:8:0:gi=1;b:8:30", "big", "own=7"]
        for action in drive.actions_of("walk", steps, {"own": lambda value: done.append(("own", value))}):
            action("start")
    assert done == [
        ("hold", "wd", 3.0),
        ("turn", -2, 6.0),
        ("press", "f2", 2),
        ("film", "start", "a:8:0:gi=1;b:8:30"),
        ("own", "7"),
    ], done
    for wrong in ("turn=1.6,6", "hold=w", "hold=W,3", "face=north", "jump", "film=a", "own=7", "move=1"):
        try:
            drive.actions_of("walk", ["wait=1", wrong])
        except ValueError as error:
            assert str(error).startswith(f"walk: {wrong}: "), error
        else:
            raise AssertionError(f"{wrong} passed for a step")


def test_shots():
    """The shots of a chapter's opening by the log's cuts: the menus' and the load's own are none (Chapter 2 and 3,
    2026-12-25)."""

    def log(*clocks):
        return "\n".join(f"{at} [ 5116] | INFO  | Ray Reconstruction{check_cabin.CUT} the view" for at in clocks)

    load = ["19:20:27:807", "19:20:28:162", "19:20:28:240", "19:20:28:398"]
    text = log("19:19:50:589", *load, "19:20:34:637", "19:20:40:391", "19:20:42:958", "19:20:46:750", "19:20:48:664")
    shots = compare_film.shots_of(text, 19 * 3600 + 20 * 60 + 27.0)
    assert [round(at - 69600, 3) for at in shots] == [34.637, 40.391, 42.958, 46.75, 48.664], shots
    load = ["19:45:19:561", "19:45:19:928", "19:45:20:008", "19:45:20:166"]
    shots = compare_film.shots_of(log(*load, "19:45:24:225", "19:45:26:669"), 19 * 3600 + 45 * 60 + 19.0)
    assert [round(at - 71100, 3) for at in shots] == [24.225, 26.669], shots
    assert not compare_film.shots_of(log(*load), 19 * 3600 + 45 * 60 + 19.0)
    assert compare_film.held_step("pt:gi=1,sun=0", 1200) == ("pt", "pt:1:1200:gi=1,sun=0")
    assert compare_film.held_step("pt@300:gi=1", 1200) == ("pt", "pt:1:300:gi=1")
    assert compare_film.held_step("pt@300:gi=1", 1200, 2) == ("pt_2", "pt_2:1:300:gi=1")
    later = compare_film.cuts_of(log(*load, "19:45:24:225", "19:45:26:669"), 19 * 3600 + 45 * 60 + 24.0)
    assert [round(at - 71100, 3) for at in later] == [24.225, 26.669], later
    assert compare_film.scene_of("flight")[0] is None and compare_film.scene_of("12")[0] == 12


def test_place(root):
    report = (
        "judged to fit 98 times this window, not to 2\n"
        "pending after 32 presents 0\n"
        "entries sized past one meshlet, left unwritten, 0\n"
        "decodes taken as done without their counters 0\n"
        "Batches left out for want of room: 0\n"
    )
    with contextlib.redirect_stdout(io.StringIO()):
        assert check_place.healthy(report, 0)
        assert not check_place.healthy(report, len(report))
        assert not check_place.healthy(report.replace("fit 98", "fit 0"), 0)
        assert not check_place.healthy(report.replace("presents 0", "presents 1"), 0)
        assert not check_place.healthy(report.replace("counters 0", "counters 1"), 0)
        assert not check_place.healthy(report.replace("room: 0", "room: 1"), 0)
        assert not check_place.healthy(report.replace("unwritten, 0", "unwritten, 1") + report, len(report))
        assert not check_place.healthy(check_place.CRASH + report, 0)
        control = check_place.LIGHTING_OFF + "\nrecords read 300\n" + report.replace("fit 98", "fit 0")
        assert check_place.healthy(control, 0, True)
        assert check_place.LIGHTING_OFF == "Ray Tracing: Lighting: game lighting."
        assert not check_place.healthy(control + "Ray Tracing: Lighting: Path tracing, Performance.", 0, True)
        assert not check_place.healthy(control.replace("read 300", "read 0"), 0, True)
        assert not check_place.healthy(control + "Path tracing: ON", 0, True)
        assert not check_place.healthy(control + "Ray tracing: ON", 0, True)
        assert not check_place.healthy(report, 0, True)
        group = "356869a438b3cbf8"
        match = (
            f"Decode match {group} at present 10605, base element 1, request #21 of 32, "
            "entries 8294 grid 8294x1, stored 450837 stale 0."
        )
        assert check_place.full_decode(match, group)
        snapshot = (
            f"Mesh views {group} at present 10605 base element 1 stored 450837 stale 0 "
            "tile [12,170) hash 123 end 210 GPU floats 660 pos a/b@1 live 1/1 vertices 220 uv c/d@2 live 1/1 vertices 211"
        )
        records = match + "\n" + snapshot
        assert check_place.inspect_decodes(records, group, False)
        trace = snapshot.replace("a/b@1", "a/b@1 fmt 41 offset 0 raw 660 capacity 2640 base b sparse 1")
        trace = trace.replace("c/d@2", "c/d@2 fmt 34 offset 0 raw 422 capacity 1688 base d sparse 1") + " trace 3/4/9"
        digest = "d90173eec359f8697a78aa9eda16aa4a"
        assert mt.UV_BYTES[digest] == 8
        trace = trace.replace(" trace ", f" shader {digest} trace ")
        assert check_place.inspect_decodes(match + "\n" + trace, group, False)
        assert mt.merged([(8, 10), (20, 21), (0, 8), (4, 9)]) == [(0, 10), (20, 21)]
        assert mt.paired({7: [(12, 36)]}, {7: [(8, 24)], 8: [(0, 40)]}) == (2, 1, 2)
        assert mt.paired({7: [(12, 36)]}, {7: [(4, 12)]}) == (2, 2, 0)
        with tempfile.TemporaryDirectory() as directory:
            place = Path(directory)
            log = "Mesh transfer window 1 events 8 dropped 0\n" + trace
            (place / "ReShade.log").write_text(log, encoding="utf-8")
            data = b"".join(
                mt.ROW.pack(*event)
                for event in [
                    (12, 1, 8, 4, 2, mt.MAGIC, 0),
                    (1, 0, 1, 2640, 64, mt.CREATE, 0),
                    (2, 0, 2, 1688, 64, mt.CREATE, 0),
                    (3, 3, 1, 0, 64, mt.BARRIER, 0),
                    (5, 3, 2, 64, 1024, mt.BARRIER, 0),
                    (6, 6, 2, 128, 32, mt.WRITE, 1),
                    (7, 6, 0, 301, 4, mt.SUBMIT, 0),
                    (10, 3, 1, 1, 64, mt.READ, 1),
                    (12, 3, 0, 202, 1, mt.SUBMIT, 0),
                ]
            )
            file = place / "transfers-1.muv"
            file.write_bytes(data)
            assert mt.check(place, group)
            report = (place / "mesh-events.txt").read_text(encoding="utf-8")
            assert "UV bytes per vertex 8" in report
            assert "between 5 barrier 0x40->0x400" in report and "after 10 read [1,65)" in report
            assert "other queue submission 7 list 6 write [128,160) possible overlap [0,1680)" in report
            assert mt.overlap(mt.Event(1, 1, 2, 840, 32, mt.WRITE, 1), 840) == " outside [0,840)"
            for bad in (
                log.replace(digest, "a" * 32),
                log.replace("3/4/9", "3/9/4"),
                log.replace("3/4/9", "8/4/9"),
                log.replace("dropped 0", "dropped 1"),
                log.replace("d@2", "d@3"),
                log.replace("window 1", "window 2"),
            ):
                (place / "ReShade.log").write_text(bad, encoding="utf-8")
                assert not mt.check(place, group)
            (place / "ReShade.log").write_text(log, encoding="utf-8")
            file.write_bytes(data[:-1])
            assert not mt.check(place, group)
        control = records + " owned-video 1352511"
        assert check_place.inspect_decodes(control, group, False, True)
        assert check_place.inspect_decodes(control.replace("video", "system"), group, False, True)
        for suffix in ("", " inspect-only", " owned-video 1352510", " owned-system 1352512"):
            assert not check_place.inspect_decodes(records + suffix, group, False, True)
        assert not check_place.inspect_decodes(records + "\n" + match.replace("10605", "10606"), group, False)
        other = snapshot.replace(group, "16c541420cc6f42e")
        assert check_place.inspect_decodes(records + "\n" + other, group, False)
        assert check_place.inspect_decodes(control + "\n" + other + " inspect-only", group, False, True)
        assert not check_place.inspect_decodes(control + "\n" + other + " owned-video 0", group, False, True)
        for bad in (other.replace("211", "209"), other.split("tile")[0] + "no snapshot"):
            assert not check_place.inspect_decodes(records + "\n" + bad, group, False)
        assert not check_place.inspect_decodes(records, group, True)
        assert not check_place.inspect_decodes(records + "\n" + check_place.LIGHTING_OFF, group, True)
        assert check_place.inspect_decodes(check_place.LIGHTING_OFF + "\n" + records, group, True)
        for before, after in (
            ("10605", "10606"),
            ("element 1", "element 3"),
            ("450837", "450836"),
            ("211", "209"),
            ("live 1/1", "live 1/0"),
            ("c/d@2", "c/d@2 changed from a/b@1"),
            ("211", "211 unknown"),
            ("12,170", "12,240"),
        ):
            assert not check_place.check_mesh_views(match + "\n" + snapshot.replace(before, after), group)
        assert not check_place.full_decode(match.replace("base", "shadow mesh"), group)
        assert not check_place.full_decode(match.replace("of 32", "of 31"), group)
        assert not check_place.full_decode(match.replace("450837", "0"), group)
        assert not check_place.full_decode(f"{{{group} decode 0 #21 entries 8294 grid 8294x1}}", group)

    # One list address reused, a Size between Decodes, the GPU stopped in the second one.
    header = (
        "- list 0xabc on queue q: the first not finished #38 Dispatch; after our marker "
        '"the kept base pass and shadow mesh surveys and decodes" at #10, 10 operations before it'
    )
    row = (
        "- list 000ABC at present 70, its close: {f1 decode 0 #0 entries 13 grid 13x1} "
        "{f2 size 1} {f3 decode 2 #2 entries 12 grid 12x1} [0 base uv slot 77 heap h]"
    )
    report = "\n".join((header, row.replace("70,", "69,"), row))
    assert list(check_place.stopped_decodes(report)) == [
        "Dispatch #38 unfinished, latest trail at present 70, 3 requests, f3 decode 2 #2 entries 12 grid 12x1"
    ]
    assert not list(check_place.stopped_decodes(report + " [1 base slot 78 heap h]"))
    assert not list(check_place.stopped_decodes(report.replace("10 operations", "12 operations")))
    assert not list(check_place.stopped_decodes(report.replace(" grid ", " old ")))

    split = report + " split-decode"
    for step, name in enumerate(("indices", "positions and bounds", "UVs")):
        for index, group in enumerate(("f1", "f3")):
            run = split.replace("10 operations", f"{9 + 3 * step + index} operations")
            (line,) = check_place.stopped_decodes(run)
            assert f"({name})" in line and f"{group} decode" in line
    tiled = report.replace("13x1}", "13x1 tiles 2}").replace("12x1}", "12x1 tiles 1}") + " tiled-decode"
    snapshot = "\n- GPU survey at present 70 slot 77 #2 f3 status 1 element 3 stored 714 inactive 0 stale 0."
    for op, action, group in (
        (12, "positions and bounds", "f1"),
        (18, "UV gather tile 1 of 2", "f1"),
        (24, "UV publish tile 2 of 2", "f1"),
        (26, "UV gather tile 1 of 1", "f3"),
    ):
        sample = tiled.replace("10 operations", f"{op} operations")
        (line,) = check_place.stopped_decodes(sample + snapshot)
        assert f"({action})" in line and f"{group} decode" in line
        assert ("GPU status 1 element 3" in line) == (group == "f3")
        for wrong in ("slot 78", "present 72", "#1 f3"):
            (line,) = check_place.stopped_decodes(sample + snapshot.replace("slot 77", wrong))
            assert "GPU status" not in line
    # Same command-list address recorded one present later while the GPU was still on the first.
    reused = tiled.replace("10 operations", "26 operations")
    reused += "\n" + reused.splitlines()[-1].replace("present 70", "present 71").replace("slot 77", "slot 78")
    (diagnostic,) = check_place.stopped_decodes(reused.replace("tiled-decode", "tiled-decode inspect-only") + snapshot)
    assert "UV index inspection tile" in diagnostic and "UV gather" not in diagnostic
    (diagnostic,) = check_place.stopped_decodes(reused.replace("tiled-decode", "tiled-decode owned-uv") + snapshot)
    assert "owned UV gather tile" in diagnostic
    (line,) = check_place.stopped_decodes(reused + snapshot)
    assert "checkpointed trail at present 70" in line and "GPU status 1 element 3" in line
    other = snapshot.replace("present 70", "present 71").replace("slot 77", "slot 78")
    (line,) = check_place.stopped_decodes(reused + snapshot + other)
    assert "multiple checkpointed" in line
    for op in (14, 15, 16, 17, 19, 29, 30):
        assert not list(check_place.stopped_decodes(tiled.replace("10 operations", f"{op} operations")))
    uv = split.replace("10 operations", "16 operations")
    refresh = "\n- Refresh before decode f3 at present 71, entries 12, cut age 5, cull age 0, mips a1 to b2."
    (line,) = check_place.stopped_decodes(uv + refresh)
    assert "(UVs)" in line and "readback at present 71" in line
    for source, other in (
        ("f3", "f2"),
        ("entries 12", "entries 123"),
        ("present 71", "present 76"),
        ("present 71", "present 69"),
        ("to b2", "to a1"),
    ):
        (different,) = check_place.stopped_decodes(uv + refresh.replace(source, other))
        assert "readback" not in different
    for offset in (8, 11, 14, 17, 18):  # Place, barriers and Finish
        assert not list(check_place.stopped_decodes(split.replace("10 operations", f"{offset} operations")))

    # Even a failed launch can have staged the save. Only a new session's marker warrants a close.
    folder = os.path.join(root, "failed")
    ini = Path(root) / "settings.ini"
    original = b"[FF7RebirthRayTracing]\r\nLastSky=1 2 3\r\nLogSeconds=10\n"
    session = original.replace(b"1 2 3", b"4 5 6")
    ini.write_bytes(session)
    with (
        patch.object(check_place, "BACKUPS", Path(root) / "backups"),
        patch.object(game, "game_running", return_value=True) as running,
        contextlib.redirect_stdout(io.StringIO()),
    ):
        assert not check_place.restore_sky(ini, original)
        assert ini.read_bytes() == session
        running.return_value = False
        assert not check_place.restore_sky(ini, original + b"Other=1\n")
        assert ini.read_bytes() == session
        with patch.object(check_place.time, "strftime", return_value="same-second-"):
            assert check_place.restore_sky(ini, original)
            assert ini.read_bytes() == original
            outer = original.replace(b"LogSeconds=10", b"LogSeconds=1")
            assert check_place.restore_sky(ini, outer, staged=original)
            assert ini.read_bytes() == outer
            assert {p.read_bytes() for p in check_place.BACKUPS.glob("*/settings.ini")} == {session, original}
        # The release INI has no LastSky until the game first samples the sky.
        clean = b"[FF7RebirthRayTracing]\r\nLogSeconds=10\n\n[Other]\r\nLoad=1\r\n"
        staged = clean.replace(b"LogSeconds=10", b"LogSeconds=1\r\nCaptureKey=220")
        written = staged.replace(b"\n\n", b"\nLastSky=4 5 6\r\n\n")
        ini.write_bytes(written.replace(b"Load=1", b"Load=0"))
        assert not check_place.restore_sky(ini, clean, staged)
        ini.write_bytes(written)
        assert check_place.restore_sky(ini, clean, staged)
        assert ini.read_bytes() == clean
        ini.write_bytes(original)
    with (
        patch.object(check_place.installed_ini, "INI", str(ini)),
        patch.object(sys, "argv", ["check_place.py", folder, __file__]),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "save_files", return_value={"slot": "before"}),
        patch.object(game, "read_marker", side_effect=[{}, {"saves": {"slot": "before"}}]),
        patch.object(game, "start", return_value=1),
        patch.object(game, "close", return_value=0) as close,
        patch.object(game, "log_since", return_value="failed launch"),
        contextlib.redirect_stdout(io.StringIO()),
    ):
        assert check_place.main() == 1
        close.assert_called_once()
        assert close.call_args.args[0].put_back
        with open(os.path.join(folder, "ReShade.log"), encoding="utf-8") as log:
            assert log.read() == "failed launch"


def test_replay_settings(root):
    ini = Path(root) / "replay.ini"
    original = b"[FF7RebirthRayTracing]\r\nLogSeconds=10\nLastSky=1 2 3\r\n"
    ini.write_bytes(original)
    backups = Path(root) / "replay_backups"
    install = Path(root) / "test_install"
    addon = install / route_ab.ADDON
    addon.parent.mkdir(parents=True)
    addon.write_bytes(b"original")
    trial = Path(root) / "trial.addon64"
    trial.write_bytes(b"temporary")

    def interrupted(_started):
        assert addon.read_bytes() == b"temporary"
        assert b"LogSeconds=1\r\n" in ini.read_bytes() and b"CaptureSequence=test" in ini.read_bytes()
        ini.write_bytes(ini.read_bytes().replace(b"1 2 3", b"4 5 6"))
        raise TimeoutError("capture")

    with (
        patch.object(check_place, "BACKUPS", backups),
        patch.object(route_ab, "GAME_ROOT", str(install)),
        patch.object(check_place.installed_ini, "INI", str(ini)),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "save_files", return_value={"slot": "before"}),
        patch.object(game, "read_marker", side_effect=[{}, {}, {"saves": {"slot": "before"}}]),
        patch.object(game, "start", return_value=0) as start,
        patch.object(game, "game_in_front", return_value=True),
        patch.object(game, "log_since", return_value=""),
        patch.object(game, "close", return_value=0) as close,
        contextlib.redirect_stdout(io.StringIO()),
    ):
        try:
            check_place.replay(
                Path(root) / "replay",
                __file__,
                interrupted,
                {"LogSeconds": "1", "CaptureSequence": "test"},
                addon=trial,
            )
        except TimeoutError:
            pass
        else:
            raise AssertionError("capture timeout lost")
        close.assert_called_once()
        assert start.call_args.args[0].load_row is None and start.call_args.args[0].plain
        assert next(backups.glob("*-before-replay/replay.ini")).read_bytes() == original
        assert next(backups.glob("*-before-trial/*.addon64")).read_bytes() == b"original"
        assert addon.read_bytes() == b"original"
        assert ini.read_bytes() == original

    with patch.object(game, "game_running", return_value=True):
        try:
            check_place.replay(Path(root) / "busy", __file__, interrupted, addon=trial)
        except SystemExit as error:
            assert "Game running" in str(error)
        else:
            raise AssertionError("tried to replace a running build")
        assert not (Path(root) / "busy").exists()

    # If shutdown did not finish, leave the replacement and its recovery record alone.
    pending = Path(root) / "pending_swap"
    pending.mkdir()
    with (
        patch.object(check_place, "BACKUPS", Path(root) / "pending_backups"),
        patch.object(route_ab, "GAME_ROOT", str(install)),
        patch.object(game, "game_running", side_effect=[False, True]),
        patch.object(game, "read_marker", return_value={}),
    ):
        try:
            with check_place.trial_build(pending, trial):
                assert addon.read_bytes() == b"temporary"
        except RuntimeError as error:
            assert "--restore" in str(error)
        else:
            raise AssertionError("restored over a running game")
        assert addon.read_bytes() == b"temporary"
    assert route_ab.Changes([], str(pending)).undo() == []
    assert addon.read_bytes() == b"original"


def test_prune_backups(root):
    # The sessions' INI copies go but for the newest; a build's backup and a folder with more in it stay.
    backups = Path(root) / "prune_backups"
    names = [f"2026-12-25-0000{i:02}-before-replay" for i in range(4)]
    names += [f"2026-12-25-0001{i:02}-before-check-place-restore-a_{i}" for i in range(4)]
    for name in [*names, "2026-12-24-000000-before-final1", "2026-12-24-000001-before-replay"]:
        (backups / name).mkdir(parents=True)
        (backups / name / "FF7RebirthMods.ini").write_bytes(b"")
    (backups / "2026-12-24-000001-before-replay" / "UNDO.txt").write_bytes(b"")
    with patch.object(check_place, "BACKUPS", backups):
        check_place.prune_backups(keep=3)
    assert {d.name for d in backups.iterdir()} == {
        "2026-12-24-000000-before-final1",
        "2026-12-24-000001-before-replay",
        *names[-3:],
    }
