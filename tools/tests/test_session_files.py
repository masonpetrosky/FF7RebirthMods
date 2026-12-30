"""Interrupt the A/B runner at each point where recovery must be able to resume."""

import io
import json
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import installed_ini
import route_ab


class SessionFiles(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        game = patch.object(route_ab, "GAME_ROOT", str(self.root))
        game.start()
        self.addCleanup(game.stop)
        self.file = self.root / "original.bin"
        self.file.write_bytes(b"original")
        self.record = self.root / route_ab.RECORD
        self.change = route_ab.Changes([("fresh", self.file.name)], self.root)

    def recover(self):
        return route_ab.Changes([], self.root).undo()

    def test_interrupt_before_rename(self):
        with patch("os.rename", side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            self.change.apply()
        self.assertTrue(self.record.exists())
        self.assertEqual(self.recover(), [])
        self.assertEqual(self.file.read_bytes(), b"original")

    def test_interrupt_after_restoration(self):
        self.change.apply()
        self.file.write_bytes(b"generated")
        journal = self.record.read_bytes()
        self.assertEqual(self.recover(), [])
        self.record.write_bytes(journal)
        self.assertEqual(self.recover(), [])
        self.assertEqual(self.file.read_bytes(), b"original")

    def test_record_failure_preserves_last_good_record(self):
        self.change.apply()
        journal = self.record.read_bytes()
        with patch("os.replace", side_effect=OSError), self.assertRaises(OSError):
            self.change.rename_away(str(self.root / "another"), fresh=True)
        self.assertEqual(self.record.read_bytes(), journal)
        self.assertEqual(self.recover(), [])
        self.assertEqual(list(self.root.iterdir()), [self.file])

    def test_put_conflict_can_be_retried(self):
        source = self.root / "replacement"
        source.write_bytes(b"replacement")
        route_ab.Changes([("put", self.file.name, source)], self.root).apply()
        self.file.write_bytes(b"other writer")
        self.assertIn("DIFFER", self.recover()[0])
        self.assertEqual(self.file.read_bytes(), b"other writer")
        self.assertTrue(self.record.exists())
        self.file.unlink()
        self.assertEqual(self.recover(), [])
        self.assertEqual(self.file.read_bytes(), b"original")

    def test_measurements_require_success(self):
        args = SimpleNamespace(settle=0, watch=None, film=None, route="mock")
        for number, result in enumerate(((0, 2, 0), (0, 0, 1), (0, 0, 0))):
            folder = self.root / f"mock-{number}"
            folder.mkdir()
            (folder / "route.json").write_text(
                json.dumps({"qpc_frequency": 20, "steps": [{"qpc": [1, 4], "behind_seconds": 0}]})
            )
            with (
                self.subTest(result=result),
                patch.object(route_ab, "tool", side_effect=result),
                patch.object(route_ab, "game_running", side_effect=[True, False, False]),
                patch.object(route_ab, "keep_loaded_lines"),
            ):
                expected = not any(result)
                self.assertEqual(route_ab.run_once("mock", [], folder, args), expected)
                self.assertEqual(route_ab.finished_run(folder), expected)
                self.assertEqual(json.loads((folder / "arm.json").read_bytes())["route_exit"], result[1])

        with redirect_stdout(io.StringIO()), patch.object(route_ab, "route_frames", return_value=([], 0, 20)) as read:
            route_ab.report(self.root, ["mock"])
            read.assert_called_once_with(str(self.root / "mock-2"))

    def test_incomplete_recordings(self):
        path = self.root / "route.json"
        for data in ("{", '{"steps":[]}', '{"qpc_frequency":10,"steps":[{"qpc":[0,2],"behind_seconds":0.1}]}'):
            path.write_text(data)
            self.assertFalse(route_ab.finished_run(self.root))
        path.write_text('{"qpc_frequency":10,"steps":[{"qpc":[0,2],"behind_seconds":0}]}')
        self.assertTrue(route_ab.finished_run(self.root))
        (self.root / "arm.json").write_text('{"complete":false}')
        self.assertFalse(route_ab.finished_run(self.root))

    def test_ini_edits_and_failed_publication(self):
        original = b"[Test]\r\n;\xff\nName=before\nLast=1"
        self.file.write_bytes(original)
        with patch("os.replace", side_effect=PermissionError), self.assertRaises(PermissionError):
            installed_ini.set_key(self.file, "Test", "Name", "after")
        self.assertEqual(self.file.read_bytes(), original)
        installed_ini.set_key(self.file, "Test", "Name", "after")
        self.assertEqual(self.file.read_bytes(), original.replace(b"before\n", b"after\r\n"))
        installed_ini.set_key(self.file, "Test", "Extra", "2")
        self.assertTrue(self.file.read_bytes().endswith(b"Last=1\r\nExtra=2\r\n"))
        self.assertEqual(list(self.root.iterdir()), [self.file])


if __name__ == "__main__":
    unittest.main()
