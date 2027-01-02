"""Windows filesystem tests for game.py recovery, without Steam or the analysis packages."""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest import TestCase
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import game


def competing_runner(root):
    # A different process and the same temporary profile, between backup and publication.
    game.SAVE_FOLDERS = [str(root / "Steam")]
    game.SAVES_KEPT = str(root / "rival-kept")
    game.MARKER = str(root / "rival.json")
    with patch.object(game, "game_running", return_value=False), patch.object(game.os, "startfile", create=True):
        args = SimpleNamespace(save=None, put_back=True)
        for operation in (lambda: game.start(args), lambda: game.close(args), game.settle_saves):
            with TestCase().assertRaises(game.SessionBusy):
                operation()


def interrupted_runner(root):
    game.SAVE_FOLDERS = [str(root / "Steam")]
    game.SAVES_KEPT = str(root / "kept")
    game.MARKER = str(root / "session.json")
    with game.session_lock():
        game.write_marker({"saves": game.keep_saves()})
        (root / "Steam" / "one" / "ff7rebirth000.sav").write_bytes(b"interrupted autosave")
        os._exit(17)  # no Python cleanup and no explicit mutex release


def test_save_recovery(root):
    """A second profile, failed staging or damaged recovery data must never cost a player a slot."""
    root = Path(root)
    steam = root / "Steam"
    first, second = (steam / profile / "ff7rebirth000.sav" for profile in ("one", "two"))
    first.parent.mkdir(parents=True)
    second.parent.mkdir()
    first.write_bytes(b"A")
    second.write_bytes(b"B")
    marker = root / "session.json"
    backups = root / "kept"
    backups.mkdir()
    backup = backups / first.name
    backup.write_bytes(b"previous")
    raises = TestCase().assertRaises
    with (
        patch.object(game, "MARKER", str(marker)),
        patch.object(game, "SAVE_FOLDERS", [str(steam)]),
        patch.object(game, "SAVES_KEPT", str(backups)),
        patch.object(game, "game_running", return_value=False),
        patch.object(game, "under_way", return_value=None),
    ):
        with raises(RuntimeError):
            game.keep_saves()
        assert backup.read_bytes() == b"previous"
        second.unlink()
        other = root / "cloud" / "Steam" / "one" / first.name
        other.parent.mkdir(parents=True)
        other.write_bytes(b"A")  # Even identical account names and data cannot prove identity.
        for roots in ([str(steam), str(other.parent.parent)], [str(other.parent.parent), str(steam)]):
            with patch.object(game, "SAVE_FOLDERS", roots), raises(RuntimeError):
                game.keep_saves()
            assert backup.read_bytes() == b"previous" and first.read_bytes() == other.read_bytes() == b"A"
        alias = str(steam / "one" / "..")
        with patch.object(game, "SAVE_FOLDERS", [str(steam), alias]):
            assert game.save_files() == {str(first): game.digest(first)}
        with patch.object(game, "SAVE_FOLDERS", [str(root / "missing"), str(steam)]):
            assert game.save_files() == {str(first): game.digest(first)}
        marker.write_text("{")
        with raises(ValueError):
            game.keep_saves()
        assert backup.read_bytes() == b"previous"
        game.write_marker({"asked": []})
        with patch.object(game.os, "replace", side_effect=PermissionError), raises(PermissionError):
            game.write_marker({"asked": [1]})
        assert game.read_marker() == {"asked": []}
        original_keep = game.keep_saves

        def compete_after_backup():
            originals = original_keep()
            first.write_bytes(b"later write")
            subprocess.run([sys.executable, __file__, str(root)], timeout=20, check=True)
            assert backup.read_bytes() == b"A"
            first.write_bytes(b"A")
            return originals

        with (
            patch.object(game, "keep_saves", side_effect=compete_after_backup),
            patch.object(game, "bring_save", side_effect=OSError),
            raises(OSError),
        ):
            game.start(SimpleNamespace(save=first, load_row=None, title=False))
        kept = game.read_marker()["saves"]
        assert kept == game.save_files()
        # The first checkout has released its mutex but still owns recovery.
        owner = Path(game.journal.owner_path(game.SAVE_FOLDERS))
        assert owner.is_file()
        subprocess.run([sys.executable, __file__, str(root)], timeout=20, check=True)
        assert game.read_marker()["saves"] == kept and not (root / "rival.json").exists()
        first.write_bytes(b"session")
        second.write_bytes(b"B")
        with raises(RuntimeError):
            game.settle_saves()
        assert first.read_bytes() == b"session" and second.read_bytes() == b"B"
        second.unlink()
        backup.write_bytes(b"corrupt")
        with raises(RuntimeError):
            game.settle_saves()
        assert first.read_bytes() == b"session" and game.read_marker()["saves"] == kept
        backup.write_bytes(b"A")
        with patch.object(game, "put_back_saves"), raises(RuntimeError):
            game.settle_saves()
        assert game.read_marker()["saves"] == kept
        game.settle_saves()
        assert first.read_bytes() == b"A" and "saves" not in game.read_marker()
        assert not owner.exists() and not (root / "rival-kept").exists()

        # Interrupt both sides of publication. Only the original checkout
        # can clean an idle reservation, and a missing journal fails closed.
        game.journal.write_marker(str(owner), {"marker": str(marker)})
        with patch.object(game, "MARKER", str(root / "rival.json")), raises(game.SessionBusy), game.session_lock():
            raise AssertionError("foreign reservation ignored")
        with game.session_lock():
            assert not owner.exists()
        game.journal.write_marker(str(owner), {"marker": str(marker)})
        moved = marker.with_suffix(".interrupted")
        marker.rename(moved)
        with raises(game.SessionBusy), game.session_lock():
            raise AssertionError("missing journal ignored")
        moved.rename(marker)
        with game.session_lock():
            assert not owner.exists()
        game.write_marker({"saves": {}})
        assert owner.exists()
        assert game.close(SimpleNamespace(put_back=True)) == 0
        assert not owner.exists()
        with patch.object(game, "MARKER", str(root / "rival.json")), game.session_lock():
            assert not game.read_marker()

        crash = subprocess.run([sys.executable, __file__, str(root), "--interrupt"], timeout=20, check=False)
        assert crash.returncode == 17 and owner.exists()
        subprocess.run([sys.executable, __file__, str(root)], timeout=20, check=True)
        assert first.read_bytes() == b"interrupted autosave" and backup.read_bytes() == b"A"
        assert game.settle_saves() and first.read_bytes() == b"A" and not owner.exists()

        source = root / "replay.sav"
        ticks = b"x" * game.SAVE_TIME + (42).to_bytes(8, "little")
        first.write_bytes(ticks)
        args = SimpleNamespace(save=source, load_row=None, title=False)
        with patch.object(game.os, "startfile", create=True) as launch, patch.object(game, "wake_screen") as wake:
            for data in (b"short", bytes(game.SAVE_TIME + 8), ticks):
                source.write_bytes(data)
                assert game.start(args) == 1
                assert game.save_files() == {str(first): game.digest(first)}
                assert "saves" not in game.read_marker() and "staged_slot" not in game.read_marker()
            launch.assert_not_called()
            wake.assert_not_called()

        source.write_bytes(b"x" * game.SAVE_TIME + (43).to_bytes(8, "little"))
        manual = first.with_name("ff7rebirth002.sav")
        manual.write_bytes(source.read_bytes())
        duplicate = first.with_name("ff7rebirth003.sav")
        duplicate.write_bytes(manual.read_bytes())
        with patch.object(game, "bring_save") as stage:
            request = SimpleNamespace(save=source, load_row=None, title=False)
            assert game.prepare_replay(request, game.read_marker()) is None
            duplicate.unlink()
            saves = game.prepare_replay(request, game.read_marker())
            assert saves and request.load_row == 1 and request.reused_slot
            stage.assert_not_called()
            with patch.object(game, "wake_screen"), patch.object(game.os, "startfile", create=True) as launch:
                duplicate.write_bytes(manual.read_bytes())
                with raises(RuntimeError):
                    game.dispatch_replay(request, saves)
                duplicate.unlink()
                launch.assert_not_called()
                game.dispatch_replay(request, saves)
                launch.assert_called_once_with(game.STEAM_URL)
            assert "staged_slot" not in game.read_marker()
            with patch.object(game, "launch_pending", return_value=False):
                assert game.settle_saves()
            assert manual.read_bytes() == source.read_bytes()
        manual.unlink()
        # Neither rejected staging nor a failed ShellExecute owns a game
        # that the player starts independently in the attribution window.
        for invalid_profile in (True, False):
            request = SimpleNamespace(save=None, device_profile="invalid" if invalid_profile else None)
            with (
                patch.object(game.os, "startfile", side_effect=OSError, create=True) as launch,
                patch.object(game, "wake_screen"),
                raises(ValueError if invalid_profile else OSError),
            ):
                game.start(request)
            assert launch.call_count == int(not invalid_profile)
            failed = game.read_marker()
            assert failed["saves"] and not failed.get("asked") and not game.launch_pending(failed)
            with (
                patch.object(game, "game_running", return_value=True),
                patch.object(game, "game_pids", return_value=[123]),
                patch.object(game, "process_created", return_value=game.time.time()),
                patch.object(game, "game_windows") as windows,
            ):
                assert game.close(SimpleNamespace(put_back=True)) == 1
                windows.assert_not_called()
            assert game.settle_saves()
        now = game.time.time()
        new_action = {"asked": now, "moved": now, "task": "Starting"}
        marker = {"dispatching": now}
        with patch.object(game, "launches_asked", side_effect=[[], [new_action]]) as snapshots:
            assert game.launch_pending(marker)
            assert snapshots.call_count == 1
            assert game.launch_pending(marker)
        with patch.object(game, "steam_log", side_effect=OSError):
            assert game.launch_pending({"asked": [now - 300]})
        previous = {"asked": now - 300, "moved": now - 200, "task": "Completed"}
        with patch.object(game, "launches_asked", return_value=[previous]):
            assert game.launch_pending({"asked": [now - 300, now]})
            assert not game.launch_pending({"asked": [now - 300]})

        args.launch_timeout = 1
        with (
            patch.object(game.os, "startfile", create=True) as launch,
            patch.object(game, "wake_screen"),
            patch.object(game, "wait_for_process", return_value=False),
        ):
            assert game.start(args) == 1  # A launch request that times out still needs full recovery.
            launch.assert_called_once_with(game.STEAM_URL)
            assert args.load_row == 1 and game.read_marker()["staged_slot"]["digest"] == game.digest(source)
            pending = game.read_marker()
            close = SimpleNamespace(put_back=True)
            with patch.object(game, "launches_asked", return_value=[]):
                assert game.close(close) == 1  # Steam has not written its first line yet.
            with patch.object(game, "launches_asked", return_value=[new_action]):
                assert game.close(close) == 1  # Still pending or within the grace period.
            assert game.read_marker() == pending
            first.write_bytes(b"delayed game")
            with (
                patch.object(game, "launch_pending", return_value=False),
                patch.object(game, "game_running", side_effect=[False, True]),
            ):
                assert game.close(close) == 1
            with (
                patch.object(game, "launch_pending", return_value=False),
                patch.object(game, "game_running", side_effect=[False, False, True]),
                raises(RuntimeError),
            ):
                game.close(close)
            assert first.read_bytes() == b"delayed game" and game.read_marker() == pending
            with (
                patch.object(game, "launch_pending", return_value=False),
                patch.object(game, "session_crashed", return_value=False),
            ):
                assert game.close(close) == 0
            assert first.read_bytes() == ticks and "saves" not in game.read_marker()
            assert game.save_files() == {str(first): game.digest(first)}

        first.write_bytes(b"A")
        # An external write before close looks like session output. Keep it across
        # successive launches, including when the same revision arrives again.
        for update in (b"cloud progress", b"cloud progress", b"newer progress"):
            game.write_marker({"saves": game.keep_saves()})
            first.write_bytes(update)
            revision = game.digest(first)
            game.settle_saves()
            assert first.read_bytes() == b"A"
            game.keep_saves()
            assert (root / "save_history" / revision / first.name).read_bytes() == update
        assert {p.read_bytes() for p in (root / "save_history").glob("*/" + first.name)} >= {
            b"cloud progress",
            b"newer progress",
        }

        # A write during staging must survive recovery and a second attempt.
        game.write_marker({"saves": game.keep_saves()})
        first.write_bytes(b"session")

        def cloud_during_copy(src, dest):
            result = shutil_copy(src, dest)
            if Path(src) == backup:
                first.write_bytes(b"cloud update")
            return result

        shutil_copy = shutil.copy2
        with patch.object(shutil, "copy2", side_effect=cloud_during_copy), raises(RuntimeError):
            game.settle_saves()
        with raises(RuntimeError):
            game.settle_saves()
        assert first.read_bytes() == b"cloud update" and backup.read_bytes() == b"A"
        assert (backups / ("session-" + first.name)).read_bytes() == b"session"
        assert game.read_marker()["saves"] == kept
        first.write_bytes(b"A")  # simulated manual resolution
        game.settle_saves()

        game.write_marker({"saves": game.keep_saves()})
        first.write_bytes(b"session")
        rename = os.rename

        def cloud_after_rename(src, dest):
            rename(src, dest)
            if Path(src) == first:
                first.write_bytes(b"new arrival")

        with patch.object(game.os, "rename", side_effect=cloud_after_rename), raises(RuntimeError):
            game.settle_saves()
        held = Path(str(first) + ".ff7restore")
        assert first.read_bytes() == b"new arrival" and held.read_bytes() == b"session"
        with raises(RuntimeError):
            game.settle_saves()
        assert game.read_marker()["saves"] == kept
        held.unlink()
        first.write_bytes(b"A")
        game.settle_saves()

        game.write_marker({"saves": game.keep_saves()})
        # Kill-like exceptions before, during and immediately after publication.
        target = first.with_name("ff7rebirth028.sav")

        def partial_copy(src, dest):
            Path(dest).write_bytes(b"truncated")
            raise OSError("copy interrupted")

        with (
            patch.object(shutil, "copyfile", partial_copy),
            patch.object(game.replay, "discard_pending_copy"),
            raises(OSError),
        ):
            game.bring_save(source)
        assert not target.exists() and list(first.parent.glob("ff7stage-*.tmp"))
        assert game.settle_saves() and not list(first.parent.glob("ff7stage-*.tmp"))
        for published in (False, True):
            game.write_marker({"saves": game.keep_saves()})

            def interrupt(src, dest, published=published):
                if published:
                    rename(src, dest)
                raise KeyboardInterrupt

            with (
                patch.object(game.os, "rename", interrupt),
                patch.object(game.replay, "discard_pending_copy"),
                raises(KeyboardInterrupt),
            ):
                game.bring_save(source)
            assert target.exists() == published
            if published:
                assert target.read_bytes() == source.read_bytes()
            assert game.settle_saves() and not target.exists() and not list(first.parent.glob("ff7stage-*.tmp"))

        game.write_marker({"saves": game.keep_saves()})

        def arrival(src, dest):
            Path(dest).write_bytes(source.read_bytes())
            raise KeyboardInterrupt

        with patch.object(game.os, "rename", arrival), raises(KeyboardInterrupt):
            game.bring_save(source)
        assert game.settle_saves() and target.read_bytes() == source.read_bytes()
        target.unlink()
        game.write_marker({"saves": game.keep_saves()})
        slot_name = game.bring_save(source)
        assert slot_name is not None
        test_slot = first.with_name(slot_name)

        def identical_arrival(src, dest):
            if Path(src) == test_slot:
                duplicate = root / "duplicate"
                duplicate.write_bytes(test_slot.read_bytes())
                os.replace(duplicate, test_slot)
            rename(src, dest)

        with patch.object(game.os, "rename", identical_arrival), raises(RuntimeError):
            game.settle_saves()
        assert game.settle_saves() and test_slot.read_bytes() == source.read_bytes()
        test_slot.unlink()
        args.load_row = None
        with (
            patch.object(game, "row_of", return_value=None),
            patch.object(game.os, "rename", identical_arrival),
            raises(RuntimeError),
        ):
            game.prepare_replay(args, game.read_marker())
        assert game.settle_saves() and test_slot.read_bytes() == source.read_bytes()
        test_slot.unlink()
        game.write_marker({"saves": game.keep_saves()})
        assert game.bring_save(source) == test_slot.name

        def replace_test_slot(src, dest):
            if Path(src) == test_slot:
                test_slot.write_bytes(b"cloud before removal")
            rename(src, dest)

        with patch.object(game.os, "rename", side_effect=replace_test_slot), raises(RuntimeError):
            game.settle_saves()
        assert test_slot.read_bytes() == b"cloud before removal"
        game.settle_saves()
        assert test_slot.read_bytes() == b"cloud before removal"
        test_slot.unlink()

        game.write_marker({"saves": game.keep_saves()})
        cloud = first.with_name("ff7rebirth028.sav")
        cloud.write_bytes(b"cloud slot")
        staged = game.bring_save(source)
        assert staged == "ff7rebirth029.sav"
        game.settle_saves()
        assert not first.with_name(staged).exists() and cloud.read_bytes() == b"cloud slot"
        game.write_marker({"saves": game.keep_saves()})
        name = game.bring_save(source)
        assert name is not None
        staged = first.with_name(name)
        staged.write_bytes(b"replaced by cloud")
        game.settle_saves()
        assert staged.read_bytes() == b"replaced by cloud" and cloud.read_bytes() == b"cloud slot"


def test_dispatch_interruption():
    """A crash between the OS call and confirmation grants no process ownership."""
    previous = {"games": [[99, 1]], "asked": [game.time.time() - 100]}
    kept = {"slot.sav": "original"}
    records = [previous]
    replay = game.replay.ReplayJournal(lambda: records[-1], records.append)
    replay.reserve(kept)
    assert records[-1] == {"saves": kept}

    def interrupt():
        raise InterruptedError("OS rejected launch")

    with TestCase().assertRaises(InterruptedError):
        replay.dispatch(kept, False, interrupt)
    assert records[-1] == {"saves": kept}

    def crash():
        raise SystemExit(17)

    with TestCase().assertRaises(SystemExit):
        replay.dispatch(kept, False, crash)
    pending = records[-1]
    assert set(pending) == {"saves", "dispatching"} and game.launch_pending(pending)
    with TestCase().assertRaises(RuntimeError):
        replay.restore(pending, lambda *_: None, lambda: {})
    assert records[-1] is pending and pending["saves"] == kept
    assert replay.restore(pending, lambda *_: None, lambda: kept)
    assert records[-1] == {}


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[2] == "--interrupt":
        interrupted_runner(Path(sys.argv[1]))
    if len(sys.argv) == 2:
        competing_runner(Path(sys.argv[1]))
        sys.exit(0)
    with (
        tempfile.TemporaryDirectory(prefix="save_recovery_") as directory,
        patch.dict(os.environ, LOCALAPPDATA=directory),
    ):
        test_dispatch_interruption()
        test_save_recovery(directory)
    print("Save recovery tests passed")
