"""Failures must preserve the previously built mod, including the sidecar pak."""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from rebirthtex.iostore_writer import write_container


class PublicationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.toc = self.root / "example.utoc"
        self.chunks = [(bytes(12), b"new", None)]
        write_container(self.toc, 1, [(bytes(12), b"old" * 100, None)])
        self.toc.with_suffix(".pak").write_bytes(b"old pak")
        self.before = self.snapshot()

    def snapshot(self):
        return {p.name: p.read_bytes() for p in self.root.iterdir()}

    def test_interrupted_stream(self):
        def broken():
            yield from self.chunks
            raise KeyboardInterrupt

        with self.assertRaises(KeyboardInterrupt):
            write_container(self.toc, 2, broken())
        self.assertEqual(self.before, self.snapshot())

    def test_failed_pack(self):
        with self.assertRaises(FileNotFoundError):
            write_container(self.toc, 2, self.chunks, repak=self.root / "missing.exe")
        self.assertEqual(self.before, self.snapshot())

    @staticmethod
    def pack(args, **kwargs):
        Path(args[-1]).write_bytes(b"new pak")

    def test_failed_replace(self):
        original = Path.replace
        for suffix in (".ucas", ".pak", ".utoc"):
            def fail(source, target, ext=suffix):
                if source.parent.name.startswith(".iostore-") and source.suffix == ext:
                    raise PermissionError("locked")
                return original(source, target)

            with self.subTest(suffix=suffix), patch("subprocess.run", self.pack), patch.object(Path, "replace", fail), \
                    self.assertRaises(PermissionError):
                write_container(self.toc, 2, self.chunks, repak=Path("repak"))
            self.assertEqual(self.before, self.snapshot())

    def test_interrupted_previous_commit(self):
        backup = self.root / ".example.rollback"
        backup.mkdir()
        recovery = backup / "example.utoc"
        recovery.write_bytes(b"recovery copy")
        with self.assertRaises(FileExistsError):
            write_container(self.toc, 2, self.chunks)
        self.assertEqual(recovery.read_bytes(), b"recovery copy")
        for name, content in self.before.items():
            self.assertEqual((self.root / name).read_bytes(), content)

    def test_truncated_stage(self):
        from rebirthtex import iostore_writer

        stream = iostore_writer._stream_container

        def truncated(*args):
            stream(*args)
            args[0].with_suffix(".ucas").write_bytes(b"")

        with patch.object(iostore_writer, "_stream_container", truncated), self.assertRaises(ValueError):
            write_container(self.toc, 2, self.chunks)
        self.assertEqual(self.before, self.snapshot())

    def test_success(self):
        with patch("subprocess.run", self.pack):
            write_container(self.toc, 2, self.chunks, repak=Path("repak"))
        current = self.snapshot()
        self.assertEqual(current.keys(), self.before.keys())
        self.assertTrue(all(current[name] != value for name, value in self.before.items()))
