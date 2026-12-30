"""The session tools' own decisions, tested with no game and no Steam: python tools/test_session_tools.py

game.py      Steam's console log read into launches (the launch of 2026-12-09 that stood two minutes at an install
             script, with a second request made meanwhile); which running game is this script's to close
route_ab.py  an arm's addon=FILE change on a made-up game folder (made, undone, put back after a killed batch, never
             over a file something else wrote); an arm's fresh=PATH (the kept file away for the run and back after
             it, the run's own deleted, after a killed batch too); a run PresentMon recorded nothing of, listed by the
             ray tracing's Frame spikes lines; an arm's toggles
compare_film.py  where a chapter's opening begins in a log full of cuts
"""

import contextlib
import hashlib
import io
import json
import os
import shutil
import sys
import tempfile
import time
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_cabin
import check_lighting_modes as modes
import check_lighting_session
import check_place
import compare_film
import drive
import frame_spikes
import game
import mesh_transfers as mt
import route_ab
import scene_log

GAME_EXE = r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\ff7rebirth.exe"


def at(clock):
    """A time of 2026-12-09 on this PC's clock, as seconds."""
    return time.mktime(time.strptime("2026-12-09 " + clock, "%Y-%m-%d %H:%M:%S"))


def launch_lines(clock_tasks, action):
    return [
        f'[2026-12-09 {clock}] GameAction [AppID 2909400, ActionID {action}] : LaunchApp changed task to {task} with ""'
        for clock, task in clock_tasks
    ]


def process_line(clock, verb, pid):
    return f'[2026-12-09 {clock}] Game process {verb} : AppID 2909400 ""{GAME_EXE}"", ProcID {pid}, IP 0.0.0.0:0'


# Steam's console log of 2026-12-09, the lines game.py reads: a launch that took two seconds, then the one that stood
# at RunningInstallScript from 18:43:33 to 18:45:35 (Steam updated its shared redistributables), asked for again at
# 18:44:32 (no launch of that request's own: Steam went on with the first).
QUICK = [
    '[2026-12-09 18:32:21] ExecuteSteamURL: "steam://rungameid/2909400"',
    *launch_lines([("18:32:21", "CheckShaderDepotManifest"), ("18:32:22", "RunningInstallScript")], 107),
    *launch_lines([("18:32:22", "SynchronizingCloud"), ("18:32:23", "CreatingProcess")], 107),
    process_line("18:32:23", "added", 28496),
    *launch_lines([("18:32:23", "WaitingGameWindow"), ("18:32:23", "Completed")], 107),
    process_line("18:32:25", "updated", 27740),
]
SLOW_HELD = [
    '[2026-12-09 18:43:31] ExecuteSteamURL: "steam://rungameid/2909400"',
    *launch_lines([("18:43:31", "CheckShaderDepotManifest"), ("18:43:31", "DownloadingDepots")], 108),
    *launch_lines([("18:43:33", "RunningInstallScript")], 108),
    '[2026-12-09 18:44:32] ExecuteSteamURL: "steam://rungameid/2909400"',
]
SLOW_DONE = [
    *launch_lines([("18:45:35", "SynchronizingCloud"), ("18:45:36", "CreatingProcess")], 108),
    '[2026-12-09 18:45:36] GameAction [AppID 2909400, ActionID 108] : LaunchApp waiting for user response to CreatingProcess ""',
    process_line("18:45:36", "added", 21000),
    *launch_lines([("18:45:36", "WaitingGameWindow"), ("18:45:36", "Completed")], 108),
    process_line("18:45:38", "updated", 5940),
]


def test_world_clock():
    enter = (13, False, 4.0)
    up = (38, True, 0.4)
    down = (40, True, 0.4)
    assert game.title_inputs(None) == [enter] * 3
    assert game.title_inputs(-1) == [enter, down, enter, up, enter]
    assert game.title_inputs(2) == [enter, down, enter, down, enter]
    assert game.WORLD_LINE.search("Sun shadows ours: sun draws 214, our passes 214, skipped 0")
    assert not game.WORLD_LINE.search("Sun shadows ours: sun draws 214, our passes 0, skipped 214")
    assert game.WORLD_LINE.search("AO ours (1 ray): the game's resolves 19, first readers after them 19, our passes 19")
    assert game.WORLD_LINE.search("Ray tracing waits for Ray Reconstruction")
    loaded = "FF7 Rebirth Ray Tracing: Loaded, built from commit abc1234; sun shadows on; capture "
    assert game.CAPTURE_OFF_LINE.search(loaded + "off, survey every 5 frames")
    assert not game.CAPTURE_OFF_LINE.search(loaded + "on, survey every 5 frames")
    assert not game.CAPTURE_OFF_LINE.search("Frame capture off, survey every 5 frames")
    for mode in ("at the probes' hits", "logged only"):
        prefix = f"Lamps ({mode}): local light draws "
        assert game.WORLD_LINE.search(prefix + "103 (uniforms not read 0)")
        assert not game.WORLD_LINE.search(prefix + "0 (uniforms not read 0)")


def test_engine_crash(root):
    from types import SimpleNamespace

    import perf_session

    folder = Path(root) / "reports" / "Saved" / "Crashes" / "UE4CC-Windows-example"
    folder.mkdir(parents=True)
    report = folder / "CrashContext.runtime-xml"
    xml = (
        "<FGenericCrashContext><RuntimeProperties><ProcessId>42</ProcessId><CrashType>Crash</CrashType>"
        "<ExecutableName>ff7rebirth_</ExecutableName><ErrorMessage>PRIVATE</ErrorMessage>"
        "<PCallStack>\nff7rebirth_  0x12340000 + ae3859\nKERNEL32 0x20000000 + 100\n</PCallStack>"
        "</RuntimeProperties></FGenericCrashContext>"
    )
    with patch.object(game, "SAVE_FOLDERS", [str(Path(root) / "reports" / "Steam")]):
        for other in (xml[:40], xml.replace("ff7rebirth_", "other"), xml.replace(">Crash<", ">Ensure<")):
            report.write_text(other, encoding="utf-8")
            assert game.engine_crash((42, 0)) is None
        report.write_text(xml, encoding="utf-8")
        created = report.stat().st_mtime - 1.0
        assert game.engine_crash((42, created)) == "Crash in ff7rebirth_ + ae3859"
        assert game.engine_crash((41, created)) is None
        assert game.engine_crash((42, created + 2)) is None
        marker = {"games": [[42, created]], "saves": {"path": "hash"}}
        with (
            patch.object(game, "read_marker", return_value=marker),
            patch.object(game, "game_running", return_value=False),
            patch.object(game, "under_way", return_value=None),
            patch.object(game, "settle_saves") as settle,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            assert game.close(SimpleNamespace(put_back=True)) == 3
            settle.assert_called_once()
            assert "ae3859" in output.getvalue() and "PRIVATE" not in output.getvalue()
        # The last launch wrote a report in the logos. A timer alone used to send Enter to the dialog.
        with (
            patch.object(game, "read_marker", return_value={"games": marker["games"]}),
            patch.object(game, "under_way", return_value=None),
            patch.object(game, "game_running", return_value=False),
            patch.object(game, "keep_saves"),
            patch.object(game, "wake_screen"),
            patch.object(game, "write_marker"),
            patch.object(game.os, "startfile"),
            patch.object(game, "wait_for_process", return_value=True),
            patch.object(game, "claim"),
            patch.object(game, "wait_for", return_value=True),
            patch.object(game.time, "sleep"),
            patch.object(game, "tap") as tap,
            contextlib.redirect_stdout(io.StringIO()),
        ):
            assert game.start(SimpleNamespace(save=None, plain=True, title=False, launch_timeout=60)) == 3
            tap.assert_not_called()

    def window_class(hwnd, buf, _):
        buf.value = "#32770" if hwnd == 1 else "UnrealWindow"
        return len(buf.value)

    with patch.object(perf_session, "user32") as api:
        api.GetClassNameW.side_effect = window_class
        api.IsWindowEnabled.side_effect = lambda hwnd: hwnd != 2
        api.GetForegroundWindow.return_value = 1
        assert not perf_session.game_in_front()
        api.GetWindowThreadProcessId.assert_not_called()
        assert not perf_session.accepts_game_input(2)
        assert perf_session.accepts_game_input(3)


def test_rig_exit(root):
    """Both known shutdown faults, and cases which must stay unclassified."""
    dump = game.hang_dump
    exe = dump.Module(0x200000000, 0xC000000, "ff7rebirth_.exe")
    other = dump.Module(0x400000000, 0xC000000, "unrelated.dll")

    def fault(module, action, *offsets):
        return [(None, f"exception 0xc0000005, {action}"), *((module, module.base + i) for i in offsets)]

    cleanup = fault(exe, "writing 0x40", 0x1070587, 0x27B1990, 0x8FB098)
    for action, rva in [("reading 0x20", 0xB5880C), ("reading 0xffffffffffffffff", 0xB58879)]:
        rig = fault(exe, action, rva, 0x924C9A, 0x923991)
        assert dump.rig_exit([cleanup, [], rig])
        assert not dump.rig_exit([rig, cleanup[:-1]])
        assert not dump.rig_exit([cleanup, fault(exe, "writing 0x8", rva, 0x924C9A, 0x923991)])
        assert not dump.rig_exit([cleanup, rig[:-1]])
        assert not dump.rig_exit([cleanup + rig])
        assert not dump.rig_exit([cleanup, [(None, "scanned:"), *rig]])
        assert not dump.rig_exit([cleanup, fault(other, action, rva, 0x924C9A, 0x923991)])
        assert not dump.rig_exit([cleanup, fault(exe, action, rva, 0x924C9B, 0x923991)])
    path = Path(root) / "unreadable.dmp"
    assert not dump.rig_exit_in(path)
    path.write_bytes(b"short")
    assert not dump.rig_exit_in(path)

    # Recognition comes after restoring the saves and cannot turn a failed close into a passing test.
    for known in [True, False]:
        with (
            patch.object(game, "session_process", return_value=(42, 0)),
            patch.object(game, "game_windows", return_value=[]),
            patch.object(game, "game_running", side_effect=[True, True, False]),
            patch.object(game.time, "time", side_effect=[0, 0, 1, 31, 46]),
            patch.object(game.time, "sleep"),
            patch.object(game, "write_dump", return_value=path) as write,
            patch.object(game, "settle_saves") as settle,
            patch.object(game, "log_since", return_value=game.STUCK_EXIT_LINE),
            patch.object(dump, "rig_exit_in", return_value=known) as check,
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            assert game.close(game.argparse.Namespace(force=True)) == 3
            write.assert_called_once_with(42)
            settle.assert_called_once()
            check.assert_called_once_with(path)
            assert ("FRigVMMemoryContainer" in output.getvalue()) == known

    # The add-on ends the game at the crash itself: no dump, but the line says where.
    for at, known in [("b58879", True), ("ae3921", False)]:
        with (
            patch.object(game, "session_process", return_value=(42, 0)),
            patch.object(game, "game_windows", return_value=[]),
            patch.object(game, "game_running", side_effect=[True, False]),
            patch.object(game, "settle_saves") as settle,
            patch.object(game, "log_since", return_value=f"The game crashed while closing, at exe+0x{at}. Ending"),
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            assert game.close(game.argparse.Namespace(force=True)) == 3
            settle.assert_called_once()
            assert at in output.getvalue()
            assert ("FRigVMMemoryContainer" in output.getvalue()) == known


def test_grain():
    import chapter_tour as tour
    import numpy as np

    y, x = np.mgrid[0:512, 0:768].astype(np.float32)
    shapes = 0.02 * (1 + 0.6 * np.sin(x / 10))
    weave = shapes * (1 + 0.2 * np.sin(x * 1.3))  # its finest detail along its shapes
    streaks = np.where(x < 384, shapes * (1 + 0.4 * np.sin(y * 1.3)), weave)  # and across them, on the left
    clean, _ = tour.grain_of(np.repeat(weave[..., None], 3, axis=2))
    share, (at, _) = tour.grain_of(np.repeat(streaks[..., None], 3, axis=2))
    assert clean < 0.02, clean
    assert share > 0.25, share
    assert at < 384, at


def test_forest_log(root):
    import forest_log

    folder = Path(root) / "forest"
    folder.mkdir()
    clock = folder / "film.csv"
    clock.write_text("# unfilmed, counter 10000000 a second\n")

    def block(i):
        camera = f"{35700 + 80 * i} -19000 540" if 1 <= i <= 12 else "-103800 -204000 3700"
        return (
            f"23:59:{i:02d}:050 ADDON: 30 frames in 1.0 s. Per frame: culling 3.0. video memory: budget 14000 MB, in use 12000 MB.\n"
            f"Camera at {camera}, heading 4.0\n"
            "judged to fit 30 times this window, not to 0\n"
            "held 70000 of the 70000 control points\n"
            "Frame spikes: 0 of 30 presents came later than 50 ms (their time over those medians 0 ms in all; the slowest present 40.1 ms, the mean 33.31)\n"
            "SampleGIs at most 15 drawn and 18 kept\n"
            "GPU time of our work: 20.000 ms a present (scenes at the light draws 0.400, our ambient light's 13.500: other passes, direct light 5.100)\n"
        )

    text = "slDLSSGSetOptions frame=1 mode=0 result=0\n" + "".join(block(i) for i in range(14))
    log = folder / "ReShade.log"
    log.write_text(text)
    rows, airfield = forest_log.forest(text)
    assert len(rows) == 12 and airfield.camera[0] == -103800
    with contextlib.redirect_stdout(io.StringIO()) as output:
        forest_log.report(folder)
    assert "interior: 9 windows" in output.getvalue() and "direct 5.100" in output.getvalue()
    for bad in (
        text.replace("mode=0", "mode=1"),
        text.replace(block(6), ""),
        text.replace(block(0), ""),
        text.replace("held 70000", "held 69999"),
        text.replace("not to 0", "not to 1"),
        text.replace("direct light", "other light"),
        text.replace("Camera at 36180", "Camera at 0"),
    ):
        log.write_text(bad)
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                forest_log.report(folder)
        except ValueError:
            continue
        raise AssertionError("Accepted compromised forest timing")


def test_moving_grain():
    import cv2
    import helicopter_fg as fg
    import moving_grain as grain
    import numpy as np

    log = (
        "23:59:54:000 A new shot: 3 lamps drawn, 3 kept, 3 of the last shot\n"
        "00:00:03:740 A new shot: 2 lamps drawn, 2 kept\n"
    )
    assert fg.cut_time(log) == 3740
    originals = np.arange(3 * 8 * 8, dtype=np.uint32).reshape(3, 8, 8)
    displayed = np.repeat(originals, 2, axis=0) | np.uint32(0xC0000000)
    displayed[::2, 4, 5] ^= 1  # outside the sparse candidate key
    hits = fg.source_matches(originals, displayed)
    np.testing.assert_array_equal(hits, [-1, 0, -1, 1, -1, 2])
    pairs = np.arange(6).reshape(3, 2)
    np.testing.assert_array_equal(fg.source_positions(hits, pairs), [1, 1, 1])
    assert np.all(fg.source_matches(np.repeat(originals, 2, axis=0), displayed) == -1)
    flat = np.full((1, 100, 100), 20, np.uint32)
    rounded = np.repeat(flat, 3, axis=0)
    rounded[0, 0, 0] += 1 << 20
    rounded[1, 0, 0] += 2
    rounded[2, 0, :2] -= 1
    np.testing.assert_array_equal(fg.source_matches(flat, rounded), [0, -1, -1])
    for invalid in ([0, 0, -1, 1, -1, 2], [-1, 0, -1, 2, -1, 1], [-1, -1, -1, 1, -1, 2]):
        try:
            fg.source_positions(np.array(invalid), pairs)
        except ValueError:
            continue
        raise AssertionError("Accepted ambiguous source frames")
    clock = np.concatenate([30 * i + np.arange(rate) * 2 for i, rate in enumerate([4, 4, 4, 6, 6, 6, 6])])
    groups = fg.bursts(clock, clock, 0, 200)
    assert len(groups[4]) == 2 and len(groups[6]) == 3
    np.testing.assert_array_equal(groups[6][0], np.arange(12, 18))
    for invalid in (clock[::-1], np.delete(clock, [4, 5, 6]), clock[5:10]):
        try:
            fg.bursts(invalid, invalid, 0, 200)
        except ValueError:
            continue
        raise AssertionError("Accepted interrupted burst capture")

    # Slide textured scenery by one motion cell. A patch in the top left changes independently of the pan.
    rng = np.random.default_rng(42)
    scene = cv2.resize(rng.integers(32, 192, (60, 96), dtype=np.uint8), (768, 480))
    moving = np.roll(scene, 8, axis=1)
    noisy = moving.copy()
    noisy[48:240, 48:240] = rng.integers(32, 192, (192, 192), dtype=np.uint8)
    pictures = [(0, 0, scene), (1, 1 / 60, moving), (2, 2 / 60, noisy)]
    clean, dirty = grain.measure(pictures, (48, 48, 192, 192), wall=(336, 48, 96, 96))
    assert clean["change"] < grain.CABIN_LIMIT, clean
    assert dirty["change"] > 20 and dirty["peak"] > 20 and dirty["x"] < 240 and dirty["y"] < 240, dirty
    assert dirty["wall_change"] < grain.CABIN_LIMIT, dirty
    portraits = [dict(frame=i, step=1, luma=70, detail=4, change=2) for i in range(1, 90)]
    assert grain.portrait_metrics(portraits, 0) == [70, 4, 2, 2]
    for bad in (
        portraits[::3],
        portraits[:24] + portraits[30:],
        [dict(r, change=0) for r in portraits],
        [dict(r, luma=16) for r in portraits],
        [*portraits[:-1], dict(portraits[-1], step=20)],
    ):
        try:
            grain.portrait_metrics(bad, 0)
        except ValueError:
            continue
        raise AssertionError("Scored a missing or interrupted portrait")
    # Bracket the limit with the four-ray wall and the visibly noisy two-ray wall in Chapter 14.
    assert 0.55 <= grain.CABIN_LIMIT < 1.48
    cut = 1440
    rows = [
        dict(frame=i, seconds=i / 60, step=20 if i == cut else 1, luma=70, wall_luma=40) for i in range(1200, cut + 30)
    ]
    assert [r["frame"] for r in grain.panel(rows)] == list(range(1260, 1296))
    assert [r["frame"] for r in grain.panel(rows, wall=True)] == list(range(1293, 1314))
    assert [r["frame"] for r in grain.panel(rows, beam=True)] == list(range(1262, 1287))
    try:
        grain.panel(rows[:66] + rows[71:], beam=True)
    except ValueError:
        pass
    else:
        raise AssertionError("Scored an interrupted beam crossing")
    delayed = [dict(r, frame=r["frame"] + 120, seconds=r["seconds"] + 2) for r in rows]
    assert [r["frame"] for r in grain.panel(delayed, near=26)] == list(range(1380, 1416))
    for missing in (
        delayed,  # outside the default cut search
        rows[:200],  # no cut
        rows[72:],  # missed the beginning of the ceiling
        rows[:75] + rows[83:],  # froze in the middle
        [dict(row, luma=16) for row in rows],
        [*rows, rows[240]],
    ):
        try:
            grain.panel(missing)
        except ValueError:
            continue
        raise AssertionError("Scored a film without a visible panel and one unique cut")

    # Include the first new picture's brightness but never score cross-shot detail.
    view = [
        dict(
            frame=cut + i,
            seconds=(cut + i) / 60,
            step=20 if i == 0 else 1,
            luma=80 - i,
            wall_luma=16,
            change=70 if i == 0 else 0.5,
            wall_change=0,
        )
        for i in range(0, 60, 2)
    ]
    rail, edge = grain.closeup_metrics(*grain.closeup(view))
    np.testing.assert_allclose(rail[1], [80, 70, 60, 40, 25])
    assert rail[2:] == (2, 0.5) and edge[2:] == (0, 0)
    for broken in (view[:-1], view[1:], view[:10] + view[12:], [*view, view[-1]]):
        try:
            grain.closeup(broken)
        except ValueError:
            continue
        raise AssertionError("Scored a partial or repeated close-up")

    image = np.full((940, 3840), 16, dtype=np.uint8)
    assert np.isnan(grain.track_rail(image)).all()
    for x in (3660, 3760):
        image[:, :x] = 38
        seam, level = grain.track_rail(image)
        assert abs(seam - x) <= 10 and level == 38


def test_dots():
    import chapter_tour as tour
    import numpy as np

    y, x = np.mgrid[0:256, 0:384].astype(np.float32)
    rgb = np.repeat((0.05 * (1 + 0.5 * np.sin(x / 5) * np.sin(y / 5)))[..., None], 3, axis=2)
    assert len(tour.dots_of(rgb)) == 0
    rgb[60, 100] = rgb[200, 301] = 0.4
    rgb[100:140, 200:240] = 0.4  # (a lit thing is no dot)
    assert sorted(map(tuple, tour.dots_of(rgb).tolist())) == [(100, 60), (301, 200)]


def test_opening(root):
    import chapter_tour as tour
    import numpy as np

    folder = Path(root) / "opening"
    folder.mkdir()
    (folder / "FF7RebirthMods.addon64").write_bytes(b"abc")
    profile = folder / "ff7rebirthdevice.sav"
    profile.write_bytes(b"profile")
    request = tour.argparse.Namespace(
        folder=folder, chapter=2, mode="pt", quality=False, ini=["PathQuality=0"], device_profile=profile
    )
    addon = folder / "FF7RebirthMods.addon64"
    with (
        patch.object(
            sys,
            "argv",
            [
                "chapter_tour.py",
                "opening",
                str(folder),
                "2",
                "pt",
                "--addon",
                str(addon),
                "--device-profile",
                str(profile),
            ],
        ),
        patch.object(tour.check_place, "replay", return_value=False) as replay,
    ):
        assert tour.main() == 1
        assert replay.call_args.kwargs == dict(addon=addon, device_profile=profile)
    with patch.object(tour.game, "GAME_DIR", str(folder)):
        tour.note_opening(request, "cuts:4:1:cuts=2,pt_debug=2")
        try:
            tour.note_opening(request, "cuts:4:1:cuts=2")
        except FileExistsError:
            pass
        else:
            raise AssertionError("overwrote the earlier capture request")
    assert json.loads((folder / "opening_request.json").read_text()) == {
        "chapter": 2,
        "mode": "pt",
        "quality": False,
        "ini": ["PathQuality=0"],
        "sequence": "cuts:4:1:cuts=2,pt_debug=2",
        "addon_sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "device_profile_sha256": hashlib.sha256(b"profile").hexdigest(),
    }
    meta = dict(
        width=64,
        height=32,
        bytes_per_pixel=4,
        frames=4,
        cuts=2,
        every=1,
        scale=1,
        dxgi_format=24,
        color_space="hdr10_pq",
    )
    (folder / "cuts.json").write_text(json.dumps(meta), encoding="utf-8")
    raw = folder / "cuts.raw"
    raw.write_bytes(np.random.default_rng(4).bytes(64 * 32 * 4 * 4))
    whole = tour.film.frame(meta, raw, 64 * 32 * 4, 2)
    crop = tour.film.frame(meta, raw, 64 * 32 * 4, 2, (14, 3, 45, 28))
    np.testing.assert_array_equal(crop, whole[3:28, 14:45])
    # HDR10 neutral code 520 is about 100 nits, independent of the game's paper white.
    packed = np.array([520 | (520 << 10) | (520 << 20)], dtype=np.uint32)
    neutral = tour.film.decode_frame_to_scrgb(packed, 1, 1, 24, "hdr10_pq")
    np.testing.assert_allclose(tour.luminance_nits(neutral), 100, atol=1)
    dots = np.zeros((32, 32, 3), dtype=np.float32)
    dots[8, 8] = 1.5 / 80
    dots[20, 20] = 2.5 / 80
    np.testing.assert_array_equal(tour.dots_of(dots), [[20, 20]])
    region = dict(meta, width=1536, height=570, crop=[2304, 630, 3840, 1200])
    hair_box = (2400, 943, 2770, 1144)
    assert tour.inn_patch(region, hair_box) == (96, 313, 466, 514)
    panel = np.full((80, 270), 2.0)
    panel[:, 193] = 0.1
    panel[:, 211:225] = 3.0
    assert tour.door_panel(panel, 190) == (193, 3.0, 2.0)
    panel[:, 193] = 2.0
    panel[:, 194] = 0.1
    assert tour.door_panel(panel, 193) == (194, 3.0, 2.0)
    # A delayed jump at the jamb missed the old panel comparison. Ignore the trim just beyond it.
    panel[:, 114:124] = 10.0
    assert tour.jamb_light(panel, 194) == 2.0
    panel[:, 124:134] = 6.0
    assert tour.jamb_light(panel, 194) == 6.0
    index, ratio = tour.edge_rise([0.907, 0.856, 0.828, 2.551, 3.173, 3.224])
    assert index == 3 and 3.07 < ratio < 3.09
    assert tour.edge_rise([0.863, 0.809, 0.763, 0.733])[1] <= 1.25
    with np.testing.assert_raises(ValueError):
        tour.edge_rise([0.0, 1.0])
    assert tour.door_panel(panel, 193) == (194, 3.0, 2.0)
    # The game lights the recess. The darker patch on the opposite side of the bevel is a false match.
    shallow = np.ones_like(panel)
    shallow[:, 180] = 0.81
    shallow[:, 184] = 1.8
    shallow[:, 196] = 0.85
    assert tour.door_panel(shallow, 190, bevel=True) == (196, 1.0, 1.0)
    # Median channel shares, not mean brightness or a ratio taken before the median.
    hair = np.array([[[1.0, 2.0, 1.0], [1.0, 2.0, 1.0], [1.0, 30.0, 1.0]]])
    np.testing.assert_allclose(tour.hair_sample(hair), (80 * 1.7152, 50))
    for fn, values in (
        (tour.door_panel, (np.ones_like(panel), 193)),
        (tour.door_panel, (panel, 182)),
        (tour.jamb_light, (panel, 69)),
        (tour.door_panel, (shallow, 190)),
        (tour.door_panel, (np.ones_like(panel), 190, True)),
        (tour.hair_sample, (np.zeros_like(hair),)),
        (tour.inn_patch, (dict(region, color_space="srgb"), hair_box)),
        (tour.inn_patch, (region, (100, 943, 2770, 1144))),
    ):
        with np.testing.assert_raises(ValueError):
            fn(*values)
    times = folder / "cuts.times.txt"
    valid = "0 100 a 1\n1 101 b 1\n2 102 c 2\n3 103 d 2\n"
    times.write_text(valid, encoding="utf-8")
    assert tour.burst(folder, "cuts", 2)[-1] == [2, 3]

    def rejected(cut):
        try:
            tour.burst(folder, "cuts", cut)
        except ValueError:
            return
        raise AssertionError("Incomplete or disordered shot accepted")

    rejected(3)
    for bad in (valid[:-10], valid.replace("103", "102"), valid.replace("d 2", "d 1"), valid.replace("c 2", "c 1")):
        times.write_text(bad, encoding="utf-8")
        rejected(2)
    times.write_text(valid, encoding="utf-8")
    raw.write_bytes(raw.read_bytes()[:-1])
    rejected(2)

    # The one moving 12 pixels survives. A 9 x 9 flash is too big to be a speck but still needs reporting.
    last = np.zeros((90, 128), dtype=np.float32)
    now = np.zeros_like(last)
    last[8, 8] = last[8, 40] = last[8, 64] = last[8, 112] = last[40:49, 40:49] = 0.125
    now[8, 124] = 0.125
    assert tour.count_spots(last, now, (0, 0), 32) == ([3, 1, 1], 84, 0.125)
    assert tour.count_spots(last, last, (0, 0), 32) == ([0, 0, 0], 0, 0.0)
    last[8, 40] = 0
    assert tour.count_spots(last, now, (32, 0), 32)[0] == [2, 0, 1]


def test_cabin_cut():
    # Extra reset before the sequence, midnight during it, then a cut after it.
    clocks = (
        "23:59:29:000",
        "23:59:41:000",
        "23:59:44:820",
        "23:59:47:340",
        "23:59:49:850",
        "23:59:51:840",
        "23:59:55:520",
        "00:00:00:860",
        "00:00:07:191",
    )
    lines = [f"{clock} {check_cabin.CUT}\n" for clock in clocks]

    def find(frames):
        return check_cabin.find_shot("".join(frames), (3.82, 2.50, 2.50, 2.00, 3.67, 5.35))

    assert find(lines[:7]) is None
    assert find(lines) == (8, 0.86)
    assert find(lines[1:]) == (7, 0.86)


def test_cabin_pulses():
    from unittest.mock import patch

    import cabin_sweep as sweep
    import numpy as np

    # A millisecond clock can repeat even as QPC advances. Keep both frames.
    pair = [(10000, "23:59:59:999"), (11760, "23:59:59:999")]
    values = sweep.capture_times([*pair, (22000, "00:00:00:011")], 1000000, 0)
    np.testing.assert_allclose(values, [-0.001, -0.001, 0.011])
    for invalid in [(11760, "00:00:00:000"), (12000, "23:59:59:998"), (12000, "00:00:00:030")]:
        with np.testing.assert_raises(ValueError):
            sweep.capture_times([*pair, invalid], 1000000, 0)

    for message, expected in (
        ("; Ray tracing, GI Performance, reflections Performance,", "RT Performance"),
        ("; Path tracing, Quality, 8192 probes", "PT Quality"),
        ("older path tracer", "PT"),
    ):
        with patch.object(Path, "read_text", return_value=message):
            assert sweep.label(Path("test")) == expected

    # Match a translated patch from a compact run against the same scene
    # recorded one sample per 2x2 display pixels. A closer pattern beyond
    # the next cut must never win.
    pq = np.random.default_rng(1).integers(200, 450, (540, 960), dtype=np.uint32)
    target = pq | (pq << 10) | (pq << 20)
    high = target.repeat(2, 0).repeat(2, 1)
    crops = (420, 310, 472, 336)
    times, cuts = np.array([1.0, 1.09, 1.11]), {20: 0.0, 21: 1.1}
    fixed = sweep.aligned((high[None], times[:1], cuts), 20, 1.0, crops)
    trial = np.stack([target[::-1], np.roll(target, (-8, 15), axis=(0, 1)), target])
    shifted = sweep.aligned((trial, times, cuts), 20, 1.0, crops, fixed)
    assert shifted is not None and fixed is not None
    assert shifted[0] == times[1] and shifted[1] > 0.999 and shifted[2] == fixed[2]
    assert sweep.aligned((trial[-1:], times[-1:], cuts), 20, 1.0, crops, fixed) is None

    # The title can add a cut. Neither a decode before the suspect shot nor a truncated run counts.
    for lead in (0, 1):
        times = [0, 4, 8, 9.67, 11.64, 13.82]
        stamps = ([0] * lead) + times + list(range(15, 28))
        cuts = [
            f"00:00:{int(t):02}:{round(1000 * (t % 1)):03} {sweep.cabin.CUT} mark{i - lead + 9}\n"
            for i, t in enumerate(stamps)
        ]
        log = "".join(cuts) + (check_place.WINDOW + "\n") * 9
        assert not sweep.river_log(log)
        tail = sweep.river_log(log + check_place.WINDOW)
        assert "mark18" not in tail and "mark19" in tail and "mark27" in tail

    group = sweep.STREAM_GROUP
    river = (
        log
        + check_place.WINDOW
        + f"\nDecode match {group} at present 9102, base element 0, request #0 of 1, "
        + "entries 19189 grid 19189x1, stored 1080562 stale 0.\n"
        + f"Group {group}: 63 of 63 prefabs have a BLAS (64.0 MB)."
    )
    with contextlib.redirect_stdout(io.StringIO()):
        assert sweep.river_ready(river)
        assert not check_place.full_decode(sweep.river_log(river), group)
        assert sweep.river_ready(
            river.replace("#0 of 1", "#31 of 32").replace("19189 grid 19189x1", "65537 grid 32769x2")
        )
        for key, invalid in (
            ("63 of 63", "62 of 63"),
            ("base element", "shadow element"),
            ("#0 of 1", "#1 of 1"),
            ("19189x1", "19188x1"),
            ("1080562", "0"),
            ("stale 0", "stale 1"),
            (group, "deadbeef"),
        ):
            assert not sweep.river_ready(river.replace(key, invalid))

    # Neutral PQ samples. A flash may span two frames, unlike a sustained lighting change.
    raw = np.zeros((6, 96, 144), np.uint32)
    times = np.arange(6) / 10
    raw[2:4] = 512 * (1 + 1024 + 1024**2)
    assert [i for i, _, _ in sweep.bright_pulses(raw, times)] == [2, 3]
    assert not list(sweep.bright_pulses(raw, times * 5))
    raw[4:] = raw[2]
    assert not list(sweep.bright_pulses(raw, times))

    # At a cut, compare the first frame only with the new shot. Reject sparse and partial evidence.
    bright = 960 * (1 + 1024 + 1024**2)
    burst = np.full_like(raw, raw[-1])
    burst[0] = bright
    assert [i for i, _, _ in sweep.bright_pulses(burst, times / 3)] == [0]
    assert not list(sweep.bright_pulses(burst, times))
    assert not list(sweep.bright_pulses(burst, times / 3 + 0.2))
    burst[:] = bright
    assert not list(sweep.bright_pulses(burst, times / 3))

    # A single bright or dark frame too small for the broad pulse test.
    burst[:] = 450 * (1 + 1024 + 1024**2)
    burst[0] = 480 * (1 + 1024 + 1024**2)
    assert not list(sweep.bright_pulses(burst, times / 4))
    change = sweep.first_step(burst, times / 4)
    assert change is not None and change[0] > 0.25 and abs(change[1]) < 1e-6
    assert sweep.first_step(burst, times / 4 + 0.02) is None and sweep.first_step(burst, times) is None
    burst[0] = 420 * (1 + 1024 + 1024**2)
    change = sweep.first_step(burst, times / 4)
    assert change is not None and change[0] < -0.25
    burst[:] = 0
    assert sweep.first_step(burst, times / 4) is None
    # A legitimate change at a cut must not hide a one-present flash inside the next shot.
    raw[2] = 0
    shot = (raw, times, {14: 0, 15: 0.3, 16: 0.6})
    assert sweep.check_pulses("test", shot, range(14, 16), step=9)
    raw[4] = 960 * (1 + 1024 + 1024**2)
    assert not sweep.check_pulses("test", shot, range(14, 16), step=9)

    # Loading and the first change of scene come before the cabin. A shorter
    # recording cannot qualify the whole route, even if all cabin checks pass.
    times = np.arange(-1, 481) * 0.05
    raw = np.zeros((len(times), 18, 18), np.uint32)
    cuts = {i: i - 4 for i in range(4, 28)}
    with patch.object(sweep, "load", return_value=(raw, times, cuts)):
        assert sweep.check_flashes(None, True, approach=True)
        raw[61] = bright
        assert sweep.check_flashes(None, True)
        assert not sweep.check_flashes(None, True, approach=True)
    with patch.object(sweep, "load", return_value=(raw[2:], times[2:], cuts)):
        assert not sweep.check_flashes(None, True, approach=True)

    # A log can reach the river after the actual recording ended. The long check needs footage
    # past the late cabin cut, while the short recording intentionally finishes earlier.
    for stop in (19, 26, 27):
        seconds = np.arange(0, stop - 14 + 0.1, 0.2)
        frames = np.zeros((len(seconds), 18, 18), np.uint32)
        marks = {n: n - 14 for n in range(14, 28)}
        with patch.object(sweep, "load", return_value=(frames, seconds, marks)):
            assert sweep.check_flashes(Path("test"))
            assert sweep.check_flashes(Path("test"), require_river=True) == (stop == 27)


def test_cabin_trial():
    import cabin_trial as trial
    import numpy as np

    source = (trial.ROOT / "RayTracing/src/path_indirect.hlsl").read_text(encoding="utf-8")
    cases = json.loads((trial.ROOT / "tools/cabin_trial.json").read_text())
    generated = trial.shader(source, cases, 3)
    assert generated.count(trial.ANCHOR.removeprefix("const ")) == 1 and "^ 3u" in generated
    assert "trial != 0u || known.w > 0" in generated
    assert generated.index("trial == 3u") < generated.index("(estimate - kNeutralAlbedo) * unlearned")
    try:
        trial.shader(source.replace(trial.ANCHOR, ""), cases, 0)
    except ValueError:
        pass
    else:
        raise AssertionError("A stale trial template must fail before building")

    frames = np.zeros((3, 432, 552), np.float32)
    whole, torso, sites = trial.scores(frames, 0)
    with contextlib.redirect_stdout(io.StringIO()) as output:
        trial.report({"cases": cases, "rotation": 0}, np.arange(3), whole, torso, sites, np.array([0]))
    assert "Inconclusive" in output.getvalue()
    frames[1] = 1
    _, torso, sites = trial.scores(frames, 0)
    assert np.all(sites > 0) and np.array_equal(torso[0], sites)
    frames[1] = 0
    # (2208, 864) is the centre of an odd-row, even-column square. Exclude the nearby edge.
    frames[1, 216, 336] = 1
    frames[1, 216, 320] = 1
    for rotation in range(4):
        _, torso, _ = trial.scores(frames, rotation)
        assert torso.sum() == 1 and torso[0, 2 ^ rotation] == 1


def test_steam_launches():
    launches = game.steam_launches("\n".join(QUICK + SLOW_HELD + SLOW_DONE))
    assert [launch["action"] for launch in launches] == ["107", "108"], launches
    assert launches[0] == {"action": "107", "asked": at("18:32:21"), "moved": at("18:32:23"), "task": "Completed",
                           "pids": [28496, 27740]}, launches[0]  # fmt: skip
    assert launches[1] == {"action": "108", "asked": at("18:43:31"), "moved": at("18:45:36"), "task": "Completed",
                           "pids": [21000, 5940]}, launches[1]  # fmt: skip
    held = game.steam_launches("\n".join(QUICK + SLOW_HELD))[1]
    assert held["task"] == "RunningInstallScript" and held["moved"] == at("18:43:33") and held["pids"] == [], held
    # A game that comes up minutes after a launch's last line is not that launch's (started without Steam's launch).
    late = game.steam_launches("\n".join([*QUICK, process_line("18:40:00", "added", 777)]))
    assert late[0]["pids"] == [28496, 27740], late
    # Steam counts its actions afresh after a restart: the same number after "Completed" is a new launch.
    again = game.steam_launches("\n".join(QUICK + launch_lines([("19:00:00", "CheckShaderDepotManifest")], 107)))
    assert [(launch["asked"], launch["task"]) for launch in again] == [
        (at("18:32:21"), "Completed"),
        (at("19:00:00"), "CheckShaderDepotManifest"),
    ], again


def test_whose_game(root):
    os.makedirs(root)
    log = os.path.join(root, "console_log.txt")
    game.steam_log = lambda: log
    game.MARKER = os.path.join(root, "build", "game_session.json")
    first, second = at("18:43:31") + 0.4, at("18:44:32") + 0.2  # this script's two requests
    steam_began = at("18:00:00")  # the running Steam began before every launch of the cases but where one says

    def state(lines, marker, running, steam=steam_began):
        """Steam's log, the marker, the running game's processes (number -> when it began) and when the running
        Steam began (None: none runs) for one case."""
        open(log, "w", encoding="utf-8").write("\n".join(lines) + "\n")
        game.write_marker(marker)
        game.game_pids = lambda: sorted(running)
        game.process_created = running.get
        game.steam_started = lambda: steam

    # While Steam stands at the install script: under way for the first request, and for a marker with both; the
    # second request alone has no launch (the marker keeps a day's requests, so the first is never missing).
    state(QUICK + SLOW_HELD, {"asked": [first]}, {})
    held, both = game.under_way(game.read_marker()), game.under_way({"asked": [first, second]})
    assert held is not None and held["task"] == "RunningInstallScript", held
    assert both is not None and both["asked"] == at("18:43:31"), both
    assert game.under_way({"asked": [second]}) is None and game.under_way({}) is None
    assert not game.ours()
    # A launch Steam left unfinished before it restarted, or with no Steam running, is gone; a finished one stays.
    state(QUICK + SLOW_HELD, {"asked": [at("18:32:21"), first]}, {}, steam=at("18:44:00"))
    assert game.under_way(game.read_marker()) is None
    assert [launch["action"] for launch in game.launches_asked(game.read_marker())] == ["107"]
    state(QUICK + SLOW_HELD, {"asked": [first]}, {}, steam=None)
    assert game.under_way(game.read_marker()) is None
    # Steam holds a launch for a person's answer (2026-12-11: its cloud sync failed 20 s into the launch): said once
    # it has stood HELD_AFTER; a launch that goes on passes such a line within its second (CreatingProcess "").
    cloud = [
        '[2026-12-09 18:50:00] ExecuteSteamURL: "steam://rungameid/2909400"',
        *launch_lines([("18:50:00", "CheckShaderDepotManifest"), ("18:50:01", "SynchronizingCloud")], 109),
        "[2026-12-09 18:50:21] GameAction [AppID 2909400, ActionID 109] : LaunchApp waiting for user response to "
        'SynchronizingCloud "syncfailed"',
    ]
    state(QUICK + cloud, {"asked": [at("18:50:00") + 0.3]}, {})
    held = game.under_way(game.read_marker())
    assert held is not None and held["waiting"] == 'SynchronizingCloud "syncfailed"', held
    assert held["moved"] == at("18:50:21") and held["task"] == "SynchronizingCloud", held
    assert not game.held_for_answer(held, at("18:50:25")) and game.held_for_answer(held, at("18:50:31"))
    note = game.held_note(held)
    assert 'at 18:50:00 for a person\'s answer to SynchronizingCloud "syncfailed" (since 18:50:21)' in note, note
    state(QUICK + SLOW_HELD + SLOW_DONE[:3], {"asked": [first]}, {})
    passing = game.under_way(game.read_marker())
    assert passing is not None and passing["waiting"] == 'CreatingProcess ""', passing
    assert not game.held_for_answer(passing, at("18:45:37")) and not game.held_for_answer(None)
    # A launch that is done is not under way.
    state(QUICK + SLOW_HELD + SLOW_DONE, {"asked": [first, second]}, {5940: at("18:45:36") + 0.3})
    assert game.under_way(game.read_marker()) is None
    # The game Steam started two minutes after the request is this script's by Steam's log ...
    assert game.ours()
    # ... not without the request in the marker (the user's own launch) ...
    state(QUICK + SLOW_HELD + SLOW_DONE, {"asked": [at("12:00:00")]}, {5940: at("18:45:36") + 0.3})
    assert not game.ours()
    state(QUICK + SLOW_HELD + SLOW_DONE, {}, {5940: at("18:45:36") + 0.3})
    assert not game.ours()
    # ... and not a process that began before the launch did (its number given out again by Windows).
    state(QUICK + SLOW_HELD + SLOW_DONE, {"asked": [first]}, {5940: at("18:40:00")})
    assert not game.ours()
    # Steam's last line of a launch comes a second before the game's own process and two before the log names it
    # (2026-12-09 21:04:28: a start gave up there and close left the game open). The start still waits then ...
    done = QUICK + SLOW_HELD + SLOW_DONE[:-1]  # "Completed" at 18:45:36, the game's own process not named yet
    state(done, {"asked": [first]}, {})
    assert game.under_way(game.read_marker()) is None
    assert game.coming(game.read_marker(), at("18:45:36") + 0.7)
    assert not game.coming(game.read_marker(), at("18:46:30")) and not game.coming({}, at("18:45:37"))
    # ... a launch Steam has not finished may bring the game however long it stands ...
    state(QUICK + SLOW_HELD, {"asked": [first]}, {})
    assert game.coming(game.read_marker(), at("19:30:00"))
    # ... and a game that began by then is this script's without its name, one that began minutes later is not.
    state(done, {"asked": [first]}, {5940: at("18:45:36") + 0.8})
    assert game.ours()
    state(done, {"asked": [first]}, {5940: at("18:50:00")})
    assert not game.ours()
    state(done, {"asked": [at("12:00:00")]}, {5940: at("18:45:36") + 0.8})
    assert not game.ours()
    # A process the marker names is this script's by its number and the time it began together.
    state(QUICK, {"games": [[27740, at("18:32:24") + 0.5]]}, {27740: at("18:32:24") + 0.6})
    assert game.ours()
    state(QUICK, {"games": [[27740, at("18:32:24") + 0.5]]}, {27740: at("20:15:00")})
    assert not game.ours()
    # claim() keeps the marker's requests and names what runs.
    state(QUICK, {"asked": [at("18:32:21")]}, {27740: at("18:32:24")})
    game.claim()
    marker = game.read_marker()
    assert marker["asked"] == [at("18:32:21")] and marker["games"] == [[27740, at("18:32:24")]], marker
    # Timeout recovery is a failure, even if we recovered all the saves.
    process = game.session_process()
    assert process == (27740, at("18:32:24"))
    with (
        contextlib.redirect_stdout(io.StringIO()),
        patch.object(game.subprocess, "run") as kill,
        patch.object(game, "write_dump") as dump,
        patch.object(game.time, "sleep"),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "settle_saves") as restore,
    ):
        assert game.force_close(process) == 4
        kill.assert_called_once_with(["taskkill", "/F", "/PID", "27740"], capture_output=True)
        restore.assert_called_once_with()
        # Multiple games or a new instance reusing the same PID. Never touch either.
        state(QUICK, marker, {27740: process[1], 11010: process[1] + 12})
        assert not game.ours()
        assert game.force_close(process) == 1
        state(QUICK, marker, {27740: process[1] + 50})
        assert game.force_close(process) == 1
        assert kill.call_count == restore.call_count == 1
        dump.assert_called_once_with(27740)
    # A marker of the form before 2026-12-09 ({"pids": [...]}) names no game any more: nothing is closed by it.
    state(QUICK, {"pids": [27740], "started": "2026-12-09 18:32:29"}, {27740: at("20:15:00")})
    assert not game.ours()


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


def test_saves(root):
    """game.py's start keeps the save files and close puts back what a session wrote: the autosave slot 000 and the
    player's slot 27 restored (the title's Continue loads the newest of any slot), a slot the session made moved aside."""
    folder = os.path.join(root, "Steam", "76500000000000000")
    os.makedirs(folder)
    game.SAVE_FOLDERS = [os.path.join(root, "Steam")]
    game.SAVES_KEPT = os.path.join(root, "build", "saves_kept")
    game.MARKER = os.path.join(root, "build", "game_session.json")

    def write(name, data):
        with open(os.path.join(folder, name), "wb") as out:
            out.write(data)

    def read(name):
        return open(os.path.join(folder, name), "rb").read()

    for name in ("ff7rebirth000.sav", "ff7rebirth001.sav", "ff7rebirthcommon.sav"):
        write(name, b"user's " + name.encode())
    write("ff7rebirth027.sav", b"a player save")
    saves = game.keep_saves()
    assert sorted(os.path.basename(p) for p in saves) == [
        "ff7rebirth000.sav",
        "ff7rebirth001.sav",
        "ff7rebirth027.sav",
        "ff7rebirthcommon.sav",
    ], saves
    place = os.path.join(root, "place.sav")
    with open(place, "wb") as out:
        out.write(b"a test place")
    os.utime(place, (1000000000, 1000000000))
    os.utime(os.path.join(folder, "ff7rebirth001.sav"), (1500000000, 1500000000))
    assert game.bring_save(place) == "ff7rebirth028.sav"  # start --save, after keep_saves
    assert game.row_of("ff7rebirth028.sav") is None  # (no time in it)
    assert os.path.getmtime(os.path.join(folder, "ff7rebirth028.sav")) > 1500000000
    assert os.path.getmtime(place) == 1000000000
    game.write_marker({"asked": [1.0], "saves": saves})
    write("ff7rebirth000.sav", b"the session's autosave")
    write("ff7rebirth002.sav", b"a slot the session made")
    write("ff7rebirth027.sav", b"a session save")
    printed = io.StringIO()
    with contextlib.redirect_stdout(printed):
        game.settle_saves()
    assert read("ff7rebirth000.sav") == b"user's ff7rebirth000.sav", printed.getvalue()
    assert read("ff7rebirth001.sav") == b"user's ff7rebirth001.sav"
    assert read("ff7rebirth027.sav") == b"a player save"
    assert not os.path.exists(os.path.join(folder, "ff7rebirth002.sav")), printed.getvalue()
    assert not os.path.exists(os.path.join(folder, "ff7rebirth028.sav")), printed.getvalue()
    aside = sorted(os.listdir(game.SAVES_KEPT))
    for name in ("000", "002", "027"):
        assert f"session-ff7rebirth{name}.sav" in aside, aside
    assert "saves" not in game.read_marker() and game.read_marker()["asked"] == [1.0]
    with contextlib.redirect_stdout(io.StringIO()):
        game.settle_saves()  # a second close: nothing kept, nothing done
    assert read("ff7rebirth000.sav") == b"user's ff7rebirth000.sav"

    device = "ff7rebirthdevice.sav"
    write(device, b"old")
    profile = Path(root) / device
    profile.write_bytes(b"new")
    saves = game.keep_saves()
    game.write_marker({"saves": saves})
    with (
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "under_way", return_value=None),
        patch.object(game, "keep_saves") as replace_backup,
        contextlib.redirect_stdout(io.StringIO()),
    ):
        assert game.start(None) == 1
        replace_backup.assert_not_called()
        profile.write_bytes(b"truncated profile")
        try:
            game.stage_device_profile(profile)
        except ValueError:
            pass
        else:
            raise AssertionError("Staged a device profile of the wrong size")
        profile.write_bytes(b"new")
    with patch.object(game, "game_running", return_value=True):
        try:
            game.stage_device_profile(profile)
        except RuntimeError:
            pass
        else:
            raise AssertionError("Staged settings during a game")
    assert read(device) == b"old"
    with patch.object(game, "game_running", return_value=False), contextlib.redirect_stdout(io.StringIO()):
        game.stage_device_profile(profile)
        assert read(device) == b"new"
        game.settle_saves()
        assert read(device) == b"old" and game.save_files() == saves


def test_save_rows(root):
    """The row a save has in the game's list, by the time inside the files, from the nearer end."""
    times = {"000": 40, "001": 50, "027": 20, "028": 10}
    paths = {}
    for slot, when in times.items():
        path = os.path.join(root, f"ff7rebirth{slot}.sav")
        with open(path, "wb") as out:
            out.write(b"x" * game.SAVE_TIME + when.to_bytes(8, "little") + b"x" * 8)
        paths[path] = ""
    system = os.path.join(root, "ff7rebirthcommon.sav")
    with open(system, "wb") as out:
        out.write(b"x" * 2080)
    paths[system] = ""
    with patch.object(game, "save_files", return_value=paths):
        rows = {slot: game.row_of(f"ff7rebirth{slot}.sav") for slot in times}
        assert rows == {"001": 1, "000": 2, "027": -2, "028": -1}, rows
        assert game.row_of("ff7rebirthcommon.sav") is None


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


def test_cut_light(root):
    import csv

    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "RayTracing" / "tools"))
    import cut_light
    from rdc import replay_scene

    parser = replay_scene.argparse.ArgumentParser()
    replay_scene.add_cut_options(parser, parser.add_mutually_exclusive_group())
    for opt in ("--lamp-cuts", "--night-cuts", "--place-cuts", "--switch-cuts"):
        args = parser.parse_args([opt, "8", "--cut-seed", "123"])
        replay_scene.check_cut_options(parser, args)
        assert (args.cut_option, args.cut_count, args.cut_seed) == (opt, 8, 123)
    for invalid_args in (
        "--lamp-cuts 0",
        "--cut-seed 1",
        "--place-cuts 3 --lamp-cuts 3",
        "--lamp-cuts 3 --cut-seed -1",
    ):
        with contextlib.redirect_stderr(io.StringIO()):
            try:
                replay_scene.check_cut_options(parser, parser.parse_args(invalid_args.split()))
            except SystemExit as error:
                assert error.code == 2
            else:
                raise AssertionError(f"accepted {invalid_args}")

    # Two uncut blocks followed by three cuts, one bright and one dim outlier. Exclude flicker and black.
    header = b"CUT1 32 2 2 60 2 3 0\n"
    data = np.ones((5, 60, 2, 2), dtype="<f8")
    data[:, :, 1, 0] = 0
    data[:, ::2, 1, 1] = 2
    data[2, 28:, 0, 1] = 1.75
    data[4, 4:12, 0, 0] = 0.4

    def read(name, raw):
        path = Path(root) / name
        path.write_bytes(raw)
        return cut_light.load(path)

    base = read("base.bin", header + data.tobytes())
    assert base.steady.tolist() == [[True, True], [False, False]]
    data[:2, ::2, 0, 1] = 3
    trial = read("trial.bin", header + data.tobytes())
    assert not trial.steady[0, 1]
    ratios = cut_light.ratios(trial, base)
    assert ratios.shape == (3, 60, 2) and ratios[0, 28, 1] == 1.75 / 2
    buf = io.StringIO()
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.report(base, base, csv.writer(buf))
    rows = list(csv.reader(io.StringIO(buf.getvalue())))
    assert "block   1, tile (1, 0)" in report.getvalue()
    # One tile out of two is 75% too bright in one block out of three.
    assert "30.62%  25.00%  17.68%  1.125" in report.getvalue()
    assert len(rows) == 6 and float(rows[1][-1]) == 1.75 and abs(float(rows[4][-3]) - 0.4) < 1e-9
    # A single bad first frame and one step across the boundary where the extra updates end.
    pulse = np.ones((2, 60, 1))
    pulse[0, 0] = 1.5
    pulse[1, 16:] = 0
    np.testing.assert_allclose(
        cut_light.frame_errors(pulse),
        [[0.25 / 16, 0, 0, 0.25 / 60, 0.25, 0.25 / 59], [0, 0, 1, 44 / 60, 0, 1 / 59]],
    )
    # The pair uses the control's scale even where the trial's own reference has doubled.
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.compare([(base, trial)], (1, 0, 2, 1))
    assert "Fixed tiles 1, cuts 3" in report.getvalue() and "Uncut light B/A 2.0000" in report.getvalue()
    assert "error 16-59" in report.getvalue() and "step 0-1" in report.getvalue()
    last = report.getvalue().splitlines()[-1].split()
    assert last[:3] == ["28-59", "35.36%", "35.36%"]
    assert last[-4:] == ["33.33%", "33.33%", "1", "1"]
    for pairs, box in (([(base, trial)] * 2, None), ([(base, trial)], (1, 1, 2, 2))):
        try:
            cut_light.compare(pairs, box)
        except ValueError:
            pass
        else:
            raise AssertionError("duplicate seeds or no common tiles accepted")
    # A balance change at constant luminance. Scalar exposure changes and black have no such shift.
    rgb = np.repeat(data[..., None], 3, axis=-1)
    pink = np.array([2.0, 1.0, 2.0])
    rgb[2, 0, 0, 0] = pink / (pink @ cut_light.LUMA)
    rgb[3, 0, 0, 0] = 0
    rgb[4, 0, 0, 0] = 2
    values = np.concatenate(((rgb @ cut_light.LUMA)[..., None], rgb), axis=-1).astype("<f8")
    lamps = header.replace(b"CUT1", b"CUT2 lamps")
    current = read("lamps.bin", lamps + values.tobytes())
    assert current.kind == "lamps" and current.rgb is not None and current.rgb.shape == rgb.shape
    assert np.isclose(current.shots[0, 0, 0, 0], 1.0)
    shift = cut_light.channel_shift(current.rgb[2:, 0, 0, 0], np.ones(3))
    np.testing.assert_allclose(shift[0], [20 / 3, -40 / 3, 20 / 3])
    assert np.isnan(shift[1]).all() and not shift[2].any()
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.compare([(current, current)], rgb=True)
    assert "G -13.33 pp, 1.000x light" in report.getvalue()
    assert "13.33       1       1" in report.getvalue()
    places = read("places.bin", lamps.replace(b"lamps", b"place") + values.tobytes())
    # Old and new place captures are still comparable on luminance. Don't pool different types of cut.
    assert cut_light.ratios(places, base).shape == (3, 60, 2)
    try:
        cut_light.check_pair(places, current)
    except ValueError:
        pass
    else:
        raise AssertionError("compared a lamp change with a change of place")
    try:
        cut_light.color_report(base, base.steady)
    except ValueError:
        pass
    else:
        raise AssertionError("reported RGB for an old monochrome recording")
    wrong = values.copy()
    wrong[2, 0, 0, 0, 2] *= 2
    for raw in (
        lamps + wrong.tobytes(),
        lamps + values.tobytes()[:-8],
        lamps.replace(b"lamps", b"void") + values.tobytes(),
    ):
        try:
            read("bad-color.bin", raw)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted inconsistent color or an unknown kind of cut")

    trial.seed += 1
    try:
        cut_light.ratios(trial, base)
    except ValueError:
        pass
    else:
        raise AssertionError("mismatched cut seeds accepted")
    invalid = data.copy()
    invalid[2, 0, 0, 0] = np.nan
    for raw in (b"", header + data.tobytes()[:-8], header + data.tobytes() + b"x", header + invalid.tobytes()):
        try:
            read("invalid.bin", raw)
        except ValueError:
            pass
        else:
            raise AssertionError("incomplete or extra tile data accepted")


def test_lamp_switch(root):
    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "RayTracing" / "tools"))
    import cut_light

    # Two isolated channel groups. In the first warm frame half the new
    # light arrives, with a tenth of the old still present. The other cuts are instantaneous.
    def switch_record(kind, light, other, seed=0):
        frames = np.broadcast_to(light, (5, 60, 2, 2, 3)).copy()
        if kind == "warm":
            frames[2, 0, 0, 0] = 0.5 * light + 0.1 * other
            frames[4, 40, 0, 1] += 0.2 * other  # hidden in the last window's mean
        packed = np.concatenate(((frames @ cut_light.LUMA)[..., None], frames), axis=-1)
        hdr = f"CUT2 {kind} 32 2 2 60 2 3 {seed}\n".encode()
        path = Path(root) / f"{kind}-{seed}.bin"
        path.write_bytes(hdr + packed.astype("<f8").tobytes())
        return cut_light.load(path)

    red_green, only_blue = np.array([1.0, 1.0, 0.0]), np.array([0.0, 0.0, 4.0])
    warm = switch_record("warm", red_green, only_blue)
    blue = switch_record("blue", only_blue, red_green)
    mask = warm.steady & blue.steady
    (came, left, floor), (back, stayed, _) = cut_light.switch_response(warm, blue, mask)
    assert not floor.any()
    assert came.shape == (3, 60, 4)
    np.testing.assert_allclose(came[0, 0], [0.5, 1, 1, 1])
    np.testing.assert_allclose(left[0, 0], [0.1, 0, 0, 0], atol=1e-10)
    np.testing.assert_allclose(back, 1)
    np.testing.assert_allclose(stayed, 0, atol=1e-10)
    with contextlib.redirect_stdout(io.StringIO()) as report:
        cut_light.switch_report([(warm, blue)])
    assert "10.000%" in report.getvalue() and "4 fixed tiles" in report.getvalue()
    assert "20.0000% at cut 3, frame 40, tile (1, 0)" in report.getvalue()
    wrong_seed = switch_record("blue", only_blue, red_green, 1)
    mixed = switch_record("warm", red_green + 0.002 * only_blue, only_blue, 2)
    other = switch_record("blue", only_blue, red_green, 2)
    unlit = switch_record("warm", only_blue, red_green, 3)
    same = switch_record("blue", only_blue, red_green, 3)
    for a, b, held in [
        (blue, warm, mask),
        (warm, wrong_seed, mask),
        (warm, blue, ~mask),
        (mixed, other, mask),
        (unlit, same, mask),
    ]:
        try:
            cut_light.switch_response(a, b, held)
        except ValueError:
            pass
        else:
            raise AssertionError("accepted a mismatched switch test")


def test_sdr_picture():
    import numpy as np
    from sdr_picture import to_sdr

    # (A fire of three strengths, the middle one over white; white; what an HDR screen can no more than show.)
    nits = np.array([[40, 11, 1], [600, 165, 15], [990, 272, 25], [203, 203, 203], [1000, 1000, 1000], [-5, 0, 0]])
    levels = to_sdr(nits / 80.0).astype(float)
    linear = np.where(levels <= 10, levels / 255 / 12.92, ((levels / 255 + 0.055) / 1.055) ** 2.4)
    assert np.all(np.abs(linear[:3, 1] / linear[:3, 0] - 0.275) < 0.01), "a fire changes its colour in our pictures"
    assert linear[0, 0] < linear[1, 0] < linear[2, 0] and np.all(levels[4] == 255) and np.all(levels[5] == 0)
    assert abs(linear[3, 0] - 0.52) < 0.01


def test_lighting_compare(root):
    import numpy as np

    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "RayTracing" / "tools"))
    import frame_capture
    import lighting_compare as compare

    folder = Path(root) / "lighting"
    folder.mkdir()
    path = folder / "check.raw"
    info = dict(frames=2, width=48, height=16, bytes_per_pixel=4, dxgi_format=24, color_space="hdr10_pq")
    (folder / "check.json").write_text(json.dumps(info), encoding="utf-8")
    np.random.default_rng(127).integers(0, 1 << 30, (2, 16, 48), dtype=np.uint32).tofile(path)
    decoded = compare.mean_light(folder, "check", (8, 0, 40, 16))
    reference = np.mean([frame[:, 8:40] for frame, _ in frame_capture.iter_frames_scrgb(folder, "check")], axis=0)
    assert np.allclose(decoded, reference @ (np.array([17.008, 57.216, 5.776])), rtol=1e-5)
    path.write_bytes(path.read_bytes()[:-4])
    try:
        compare.mean_light(folder, "check")
    except ValueError:
        pass
    else:
        raise AssertionError("Read an incomplete control")
    a = compare.tiles(np.arange(16 * 48, dtype=np.float32).reshape(16, 48))
    control, traced = a.copy(), 2 * a
    control[0, 1] *= 1.3  # changed in the game alone
    traced[0, 2] = traced[0, 2, ::-1]  # a different pattern at the same brightness
    result = compare.compare(dict(a=a, b=a, end=control, rt=traced), ["a", "b", "end"])
    assert (result["total"], result["kept"]) == (3, 1)
    assert result["steps"]["rt"]["p05_p50_p95_stops"] == [1, 1, 1]

    # The same 16 native pixels per side at 4K, with a moving patch in one control.
    info.update(frames=4, every=1)
    pair = [folder / "before", folder / "after"]
    for take in pair:
        take.mkdir()
        for label in ("a", "b", "end", "mix"):
            film = np.full((4, 16, 48), 333, dtype=np.uint32)
            if label == "end":
                film[:2, :, :16] += 50  # different mean
                film[1::2, :, 16:32] -= 8  # similar mean, visibly unstable
                film[::2, :, 16:32] += 8
            elif label == "mix":
                film[::2] += 75 if take == pair[0] else 20
            (take / f"{label}.json").write_text(json.dumps(info), encoding="utf-8")
            (film * np.uint32(0x100401)).tofile(take / f"{label}.raw")
    result = compare.temporal_pair(pair, ["mix"], ["a", "b", "end"])
    assert (result["total"], result["kept"]) == (3, 1)
    rt = result["steps"]["mix"]
    for metric in ("sd_4", "sd_16", "rms_step_16"):
        key = metric + "_p50_p90"
        assert result["steps"]["a"]["after"][key] == [0, 0]
        assert rt["before"][key][1] > rt["after"][key][1] > 0
    assert np.isclose(rt["after"]["rms_step_16_p50_p90"][0], 2 * rt["after"]["sd_16_p50_p90"][0])
    info.update(every=2)
    (pair[1] / "mix.json").write_text(json.dumps(info), encoding="utf-8")
    try:
        compare.temporal_pair(pair, ["mix"], ["a", "b", "end"])
    except ValueError:
        pass
    else:
        raise AssertionError("Accepted a non-consecutive sequence")


def test_lighting_timing(root):
    import bench_lighting
    import cabin_sweep

    game_settings = cabin_sweep.lighting_settings("game")
    assert game_settings["Enabled"] == game_settings["Capture"] == "0"
    for mode, high in (("default", False), ("rt", False), ("rt", True), ("pt", False), ("pt", True)):
        settings = cabin_sweep.lighting_settings(mode, high)
        assert settings["LightingMode"] == ("2" if mode == "pt" else "1")
        assert settings["AoRadius"] == "90" and settings["AoStrength"] == "0.80"
        assert settings["RtGi"] == settings["RtReflections"] == ("1" if mode == "rt" else "0")
        assert settings["BouncedLight"] == "1.00"
        assert all(v == str(int(high)) for k, v in settings.items() if k.endswith("Quality"))

    # Roll across midnight. The cut sequence runs from shot 6 to shot 27.
    times = [0, 13400, 29700, 35900, 39910, 43910, 45580, 47550, 49730]
    times.extend(49730 + i * 3400 for i in range(1, 14))
    log = ""
    for t in times:
        sec, ms = divmod(t, 1000)
        log += f"{time.strftime('%H:%M:%S', time.gmtime(86360 + sec))}:{ms:03d} {check_cabin.CUT}\n"
    start = {"qpc": 11000, "frequency": 1000, "seconds": 86360}
    end = {"qpc": 121000, "frequency": 1000, "seconds": 70}
    data = dict(mode="rt", quality=True, start=start, end=end)
    path = Path(root) / "flight.csv"
    header = "TimeInQPC,MsBetweenPresents,SwapChainAddress,PresentMode,MsGPUBusy\n"
    rows = [f"{i + 11000},25,primary,Hardware Composed: Independent Flip,18\n" for i in range(0, 110000, 25)]
    path.write_text(header + "".join(rows))
    result = bench_lighting.measure(path, data, log)
    assert result["fps"] == 40 and result["profile"] == "rt-quality" and result["p99_ms"] == 25
    assert result["gpu_busy_median_ms"] == 18 and result["median_ms"] == result["p95_ms"] == 25
    odd = [r.replace("Hardware Composed:", "Hardware:") for r in rows]  # the other kind of independent flip
    path.write_text(header + "".join([*rows[:900], *odd[900:902], *rows[902:]]))
    assert bench_lighting.measure(path, data, log)["fps"] == 40
    for invalid in (
        [*rows[:900], *odd[900:912], *rows[912:]],
        rows[:-600],
        rows[:1000] + rows[1001:],
        [*rows, rows[-1].replace("primary", "other")],
        [*rows[:900], rows[900].replace("Independent Flip", "Copy"), *rows[901:]],
        [*rows[:900], rows[900].replace(",18", ",nan"), *rows[901:]],
    ):
        path.write_text(header + "".join(invalid))
        try:
            bench_lighting.measure(path, data, log)
        except ValueError:
            continue
        raise AssertionError("Invalid flight timing accepted")


def test_flight_fps(root):
    import compare_film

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
    import cpu_hitches as cpu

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
    import flight_hitches as fh
    import numpy as np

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


def test_flight_table(root):
    import flight_table as ft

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
        for mode in ("default", "pt", "rt", "ptq", "rtq"):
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

    session = "ch12_bronco_start.sav in as a test slot\n10:00:00 rt-quality flight\nrtq_2: done in 215 s\n"
    ft.check_session_log(session, "rtq", "rtq_2")
    rejects(lambda: ft.check_session_log(session, "ptq", "rtq_2"), "wrong save")
    rejects(lambda: ft.check_session_log(session.replace("done", "failed"), "rtq", "rtq_2"), "restore")
    rejects(lambda: ft.check_profile(base.replace("NPC Motion", "Wrong"), "base"), "only Frame Limit")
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


def test_lighting_key():
    import check_lighting_key as key

    def make_log(start_off):
        lines = []

        def event(offset, message):
            stamp = time.strftime("%H:%M:%S", time.gmtime(86390 + offset))
            lines.append(f"{stamp}:000 {message}\n")

        for state in range(5):
            on = (state % 2 == 1) == start_off
            at = 14 * state
            if state:
                event(at, "Ray Reconstruction on." if on else "Ray Reconstruction off: the game's DLSS")
                if on:
                    event(at + 1, "Ray Reconstruction runs: ray tracing available")
                    event(at + 2, "Our scene started fitting the view:")
                if start_off and state == 1:
                    event(at + 5, "DLSS this window: 9800 evaluations, 600 by Ray Reconstruction")
            if not start_off or state:
                for i in range(6, 10):
                    event(at + i, f"DLSS this window: 50 evaluations, {50 if on else 0} by Ray Reconstruction")
                    event(at + i, "The frame: 20.0 ms a present")
                    event(at + i, f"GPU time of our work: {5.0 if on else 0.0} ms a present")
        return "".join(lines)

    for off in (False, True):
        log = make_log(off)
        assert not key.judge(log, off)[0]
        assert not key.judge(
            log.replace("started fitting the view:", "fits the view: judged to fit 1 times this window"), off
        )[0]
        for bad in (
            log.replace(" 0.0 ms a present", " 5.0 ms a present", 1),
            log.replace(" 0 by Ray Reconstruction", " 1 by Ray Reconstruction", 1),
            log.replace(" 50 by Ray Reconstruction", " 51 by Ray Reconstruction", 1),
            log.replace(" 50 evaluations", " 0 evaluations", 1),
            log.replace("Ray Reconstruction runs:", "missing", 1),
            log.replace("Our scene started fitting the view:", "missing", 1),
            log.replace("GPU time of our work:", "missing"),
        ):
            assert key.judge(bad, off)[0]
    assert key.judge("23:59:59:000 Ray Reconstruction: first evaluation\n" + make_log(True), True)[0]
    # A ready renderer still shows game lighting while the newly captured geometry is incomplete.
    delayed = make_log(True).replace("00:00:06:000 Our scene", "00:00:09:000 Our scene", 1)
    failures, states = key.judge(delayed, True)
    assert failures == ["press 1: no confirmed fit within 4 s"]
    assert any("fit confirmed after 5.00 s" in name for name, *_ in states)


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
    totals = check_lighting_session.check_session(scene, flight=True)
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
    # The game's light in every seventh frame, or a batch of people left out: the flicker of 2026-12-26.
    for bad, reason in (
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


def test_scene_log(root):
    """How our scene did by a log's lines: windows added up, the worst kept, the sky's last colour."""
    judged = (
        "Our scene {} the view: judged to fit {} times this window, not to {}; the last judgement's {} points nearer "
        "than 100 m: ours within 1% {}, nearer {}, farther {}, no hit {}; 0 seen past\n"
    )
    pools = (
        "Capture: 40 groups (0 new, {0} dropped; kept out of their slots 0, dropped from them unseen too long 0, for "
        "room {0}), 38 in use, 0 building; in use: copies 0.0 of 128 MB, soup {1} of 511 MB, BLAS memory 413 of 1024 "
        "MB, status words 0; copy requests 26, done 5 (sizes differ 0, no room {2}, no status word 0)\n"
    )
    ambient = "Ambient light ours. The sky {} 1.24e+04 1.96e+04 nits{} (over the window 1-2)\n"
    os.makedirs(root)
    log = os.path.join(root, "tour.log")
    with open(log, "w", encoding="utf-8") as out:
        out.write(judged.format("does not fit", 0, 10, 2000, 1000, 0, 1000, 0) + pools.format(1, 200, 3))
        out.write(judged.format("fits", 90, 0, 1000, 990, 10, 0, 0) + pools.format(2, 262, 4))
        out.write("video memory: budget 15227 MB, in use 12664 MB\nvideo memory: budget 15227 MB, in use 9000 MB\n")
        out.write(ambient.format("900", "") + ambient.format("8.36e+03", " (as the picture shows it)"))
    s = scene_log.read(log)
    assert (s.fit, s.unfit, s.soup, s.blas, s.sizes) == (90, 10, 262, 413, ("511", "1024")), s
    assert (s.dropped, s.no_room, s.groups, s.video) == (3, 7, 38, 12664), s
    assert (max(s.farther), max(s.nearer), max(s.missed)) == (0.5, 0.01, 0.0), s
    assert s.sky == "sky 8,360 12,400 19,600 nits (as the picture shows it)", s.sky
    assert "90.0%" in scene_log.describe("tour", s)


def main():
    root = tempfile.mkdtemp(prefix="session_tools_")
    kept = (game.steam_log, game.MARKER, game.game_pids, game.process_created, route_ab.GAME_ROOT)
    kept_saves = (game.SAVE_FOLDERS, game.SAVES_KEPT)
    try:
        test_world_clock()
        test_engine_crash(root)
        test_rig_exit(root)
        test_grain()
        test_moving_grain()
        test_forest_log(root)
        test_dots()
        test_opening(root)
        test_cabin_cut()
        test_lighting_key()
        test_lighting_session()
        test_lighting_timing(root)
        test_flight_fps(root)
        test_flight_table(root)
        test_flight_hitches(root)
        test_cpu_hitches(root)
        test_sdr_picture()
        test_lighting_compare(root)
        test_cut_light(root)
        test_lamp_switch(root)
        test_cabin_pulses()
        test_cabin_trial()
        test_steam_launches()
        test_steps()
        test_shots()
        test_place(root)
        test_replay_settings(root)
        test_prune_backups(root)
        test_saves(os.path.join(root, "saves"))
        test_save_rows(root)
        test_whose_game(os.path.join(root, "game_py"))
        test_swap(os.path.join(root, "swap"))
        test_fresh(os.path.join(root, "fresh"))
        test_report_by_log(root)
        test_scene_log(os.path.join(root, "scene_log"))
    finally:
        game.steam_log, game.MARKER, game.game_pids, game.process_created, route_ab.GAME_ROOT = kept
        game.SAVE_FOLDERS, game.SAVES_KEPT = kept_saves
        shutil.rmtree(root, ignore_errors=True)
    print("session tools: all passed")


if __name__ == "__main__":
    main()
