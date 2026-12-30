"""Offline launch checks run by test_session_tools.py."""

import contextlib
import io
import os
import sys
import time
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import game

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
    # second request alone has no launch. Older markers can contain both requests.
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
    assert not game.ours()  # A historical request cannot assign this process to a later one.
    state(QUICK + SLOW_HELD + SLOW_DONE, {"asked": [first]}, {5940: at("18:45:36") + 0.3})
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
    # Timing alone never authorizes control, even within the launch grace period.
    state(done, {"asked": [first]}, {5940: at("18:45:36") + 0.8})
    assert not game.ours()
    with patch.object(game.time, "sleep"), contextlib.redirect_stdout(io.StringIO()):
        assert not game.claim()
    assert "games" not in game.read_marker()
    state(QUICK, {"asked": [at("18:32:21")]}, {27740: at("19:32:24")})
    assert not game.ours()  # A Steam PID reused an hour later.
    state(QUICK[1:], {"asked": [at("18:32:21")]}, {27740: at("18:32:24")})
    assert not game.ours()  # Manual Steam launch without the requested URL.
    state(QUICK, {"asked": [at("18:32:21")]}, {234: at("18:32:24")})
    assert not game.ours()
    state(done, {"asked": [first]}, {5940: at("18:50:00")})
    assert not game.ours()
    state(done, {"asked": [at("12:00:00")]}, {5940: at("18:45:36") + 0.8})
    assert not game.ours()
    # A process the marker names is this script's by its number and the time it began together.
    state(QUICK, {"games": [[27740, at("18:32:24") + 0.5]]}, {27740: at("18:32:24") + 0.6})
    assert not game.ours()
    state(QUICK, {"games": [[27740, at("18:32:24") + 0.5]]}, {27740: at("18:32:24") + 0.5})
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
        patch.object(game, "kernel32") as kernel,
        patch.object(game, "handle_created", return_value=process[1]) as created,
        patch.object(game, "write_dump") as dump,
        patch.object(game.time, "sleep"),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "settle_saves") as restore,
    ):
        kernel.OpenProcess.return_value = 900
        kernel.WaitForSingleObject.side_effect = [258, 0]
        assert game.force_close(process) == 4
        kernel.TerminateProcess.assert_called_once_with(900, 1)
        kernel.CloseHandle.assert_called_once_with(900)
        restore.assert_called_once_with()
        created.return_value += 50
        assert game.force_close(process) == 1
        dump.assert_called_once_with(27740)
        created.return_value = process[1]
        # The original exited during dump collection. Another game now has its PID.
        dump.side_effect = lambda pid: state(QUICK, marker, {pid: process[1] + 50})
        kernel.WaitForSingleObject.side_effect = [0, 0]
        with patch.object(game, "game_running", return_value=True):
            assert game.force_close(process) == 1
        assert not game.ours()
        assert kernel.CloseHandle.call_count == 3
        # Multiple games or a new instance reusing the same PID. Never touch either.
        state(QUICK, marker, {27740: process[1], 11010: process[1] + 12})
        assert not game.ours()
        assert game.force_close(process) == 1
        state(QUICK, marker, {27740: process[1] + 50})
        assert game.force_close(process) == 1
        assert kernel.TerminateProcess.call_count == restore.call_count == 1
        assert dump.call_count == 2
    # A marker of the form before 2026-12-09 ({"pids": [...]}) names no game any more: nothing is closed by it.
    state(QUICK, {"pids": [27740], "started": "2026-12-09 18:32:29"}, {27740: at("20:15:00")})
    assert not game.ours()


def test_saves(root):
    """game.py's start keeps the save files and close puts back what a session wrote: the autosave slot 000 and the
    player's slot 27 restored (the title's Continue loads the newest of any slot), an unexpected slot preserved."""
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
    game.write_marker({"asked": [1.0], "saves": saves})
    assert game.bring_save(place) == "ff7rebirth028.sav"  # start --save, after keep_saves
    assert game.row_of("ff7rebirth028.sav") is None  # (no time in it)
    assert os.path.getmtime(os.path.join(folder, "ff7rebirth028.sav")) > 1500000000
    assert os.path.getmtime(place) == 1000000000
    write("ff7rebirth000.sav", b"the session's autosave")
    write("ff7rebirth002.sav", b"a slot the session made")
    write("ff7rebirth027.sav", b"a session save")
    printed = io.StringIO()
    log = Path(root) / "console_log.txt"
    with (
        contextlib.redirect_stdout(printed),
        patch.object(game, "steam_log", return_value=str(log)),
        patch.object(game, "steam_started", return_value=None),
    ):
        # An expired request still needs a readable log before a profile can be released.
        assert not game.settle_saves()
        assert read("ff7rebirth000.sav") == b"the session's autosave"
        assert game.read_marker()["saves"] == saves
        log.touch()
        assert game.settle_saves()
    assert read("ff7rebirth000.sav") == b"user's ff7rebirth000.sav", printed.getvalue()
    assert read("ff7rebirth001.sav") == b"user's ff7rebirth001.sav"
    assert read("ff7rebirth027.sav") == b"a player save"
    assert read("ff7rebirth002.sav") == b"a slot the session made", printed.getvalue()
    assert not os.path.exists(os.path.join(folder, "ff7rebirth028.sav")), printed.getvalue()
    aside = sorted(os.listdir(game.SAVES_KEPT))
    for name in ("000", "028", "027"):
        assert f"session-ff7rebirth{name}.sav" in aside, aside
    assert "saves" not in game.read_marker() and "asked" not in game.read_marker()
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
