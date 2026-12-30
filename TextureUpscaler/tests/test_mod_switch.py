"""Switch only temporary packs. Never query or move an installed game."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from TextureUpscaler.tools import mod_switch as mod


class SwitchTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.on, self.off = Path(tmp.name) / "on", Path(tmp.name) / "off"
        self.on.mkdir()
        self.off.mkdir()
        for file in mod.pack(self.on, "Test"):
            file.write_text(file.name)
        folders = patch.multiple(mod, ENABLED=self.on, DISABLED=self.off)
        folders.start()
        self.addCleanup(folders.stop)
        query = patch.object(mod.subprocess, "run")
        self.result = query.start().return_value
        self.addCleanup(query.stop)
        self.result.returncode = 0
        self.result.stdout = "no matching tasks"

    def assert_pack(self, folder):
        for file in mod.pack(folder, "Test"):
            self.assertEqual(file.read_text(), file.name)
        self.assertFalse(list((self.off if folder == self.on else self.on).iterdir()))

    def test_preflight(self):
        for name in ("*", "../Test", "Test?", "Test[1]"):
            with self.assertRaises(ValueError):
                mod.switch("off", name)
        for code, output in ((1, "error"), (0, ""), (0, "FF7REBIRTH_.EXE")):
            self.result.returncode, self.result.stdout = code, output
            with self.assertRaises(RuntimeError):
                mod.switch("off", "Test")
        self.assert_pack(self.on)

    def test_conflict_and_incomplete(self):
        existing = self.off / "Test.pak"
        existing.write_text("old")
        with self.assertRaises(FileExistsError):
            mod.switch("off", "Test")
        self.assertEqual(existing.read_text(), "old")
        existing.unlink()
        self.assert_pack(self.on)
        (self.on / "Test.pak").unlink()
        with self.assertRaises(FileNotFoundError):
            mod.switch("off", "Test")
        self.assertFalse(list(self.off.iterdir()))

    def test_failure_at_each_move(self):
        rename = Path.rename
        for action, src, dst in (("off", self.on, self.off), ("on", self.off, self.on)):
            for failure in range(3):
                calls = []


                def move(path, target, calls=calls, failure=failure):
                    calls.append(path.suffix)
                    if len(calls) == failure + 1:
                        raise OSError("simulated move failure")
                    return rename(path, target)

                with patch.object(Path, "rename", move), self.assertRaises(OSError):
                    mod.switch(action, "Test")
                self.assert_pack(src)
            self.assertEqual(calls[0 if action == "off" else 2], ".utoc")
            mod.switch(action, "Test")
            mod.switch(action, "Test")
            self.assert_pack(dst)
