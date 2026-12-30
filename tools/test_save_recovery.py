"""Windows filesystem tests for game.py recovery, without Steam or the analysis packages."""

import tempfile
from pathlib import Path
from types import SimpleNamespace
from unittest import TestCase
from unittest.mock import patch

import game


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
        marker.write_text("{")
        with raises(ValueError):
            game.keep_saves()
        assert backup.read_bytes() == b"previous"
        game.write_marker({"asked": []})
        with patch.object(game.os, "replace", side_effect=PermissionError), raises(PermissionError):
            game.write_marker({"asked": [1]})
        assert game.read_marker() == {"asked": []}
        with patch.object(game, "bring_save", side_effect=OSError), raises(OSError):
            game.start(SimpleNamespace(save="test"))
        kept = game.read_marker()["saves"]
        assert kept == game.save_files()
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


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="save_recovery_") as directory:
        test_save_recovery(directory)
    print("Save recovery tests passed")
