"""Switch only temporary packs. Never query or move an installed game."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rebirthtex.iostore_writer import write_container

from TextureUpscaler.tools import mod_switch as mod


class SwitchTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.on, self.off = Path(tmp.name) / "~mods", Path(tmp.name) / "~mods_disabled"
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

    def test_interrupted_publication_blocks_switch(self):
        for folder in (self.on, self.off):
            backup = folder / ".Test.rollback"
            backup.mkdir()
            with self.assertRaisesRegex(RuntimeError, "publication"):
                mod.switch("off", "Test")
            backup.rmdir()
            self.assert_pack(self.on)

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

    def test_publication_cannot_replace_split_pack(self):
        files = mod.pack(self.on, "Test")
        mod.begin_switch(self.off / ".Test.switch.json", files)
        files[-1].rename(self.off / files[-1].name)
        for folder in (self.on, self.off):
            with self.assertRaisesRegex(RuntimeError, "interrupted texture switch"):
                write_container(folder / "Test.utoc", 1, [(bytes(12), b"replacement", None)])
        self.assertFalse((self.on / "Test.utoc").exists())
        mod.switch("on", "Test")
        self.assert_pack(self.on)

    def test_resume_after_interruption(self):
        for action, src, dst in (("off", self.on, self.off), ("on", self.off, self.on)):
            for count in range(4):
                files = mod.pack(src, "Test")
                mod.begin_switch(self.off / ".Test.switch.json", files)
                if action == "off":
                    files.reverse()
                for file in files[:count]:
                    file.rename(dst / file.name)
                mod.switch(action, "Test")
                self.assert_pack(dst)
                if count != 3:
                    mod.switch("on" if action == "off" else "off", "Test")

    def test_concurrent_reverse_retry(self):
        rename = Path.rename

        def compete(source, dest):
            if source.suffix == ".utoc":
                with subprocess.Popen([sys.executable, __file__, str(self.on)]) as child:
                    self.assertEqual(child.wait(timeout=15), 0)
                self.assertTrue((self.off / ".Test.switch.json").is_file())
            rename(source, dest)

        with patch.object(Path, "rename", compete):
            mod.switch("off", "Test")
        self.assert_pack(self.off)

    def test_reverse_interrupted_disable(self):
        files = mod.pack(self.on, "Test")
        mod.begin_switch(self.off / ".Test.switch.json", files)
        for file in reversed(files[1:]):
            file.rename(self.off / file.name)
        mod.switch("on", "Test")
        self.assert_pack(self.on)

    def test_resume_rejects_replacement(self):
        files = mod.pack(self.on, "Test")
        mod.begin_switch(self.off / ".Test.switch.json", files)
        files[-1].rename(self.off / files[-1].name)
        files[0].write_text("new file")
        with self.assertRaises(RuntimeError):
            mod.switch("off", "Test")
        self.assertEqual(files[0].read_text(), "new file")
        self.assertTrue(files[1].is_file())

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


if __name__ == "__main__" and len(sys.argv) == 2:
    mod.ENABLED = Path(sys.argv[1])
    mod.DISABLED = mod.ENABLED.parent / "off"
    with (
        patch.object(mod.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, "no tasks")),
        unittest.TestCase().assertRaisesRegex(RuntimeError, "another texture operation"),
    ):
        mod.switch("on", "Test")
