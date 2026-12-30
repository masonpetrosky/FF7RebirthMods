"""Failures must preserve the previously built mod, including the sidecar pak."""

import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from rebirthtex import iostore_writer
from rebirthtex.__main__ import main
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

    def test_invalid_output_name(self):
        from rebirthtex.__main__ import cmd_build
        from rebirthtex.pack_name import validate_pack_name

        for name in (
            "../example",
            r"..\example",
            str(self.toc.with_suffix("")),
            r"C:\file",
            "A:",
            "bad.",
            "NUL",
            "com1.zip",
            "",
        ):
            with self.subTest(name=name), self.assertRaises(ValueError):
                cmd_build(Namespace(mod_name=name, out=self.root / "child"))
            self.assertEqual(self.snapshot(), self.before)
        for name in ("X", "V2.4 - 4K_P", "FF7RebirthTextureUpscaler_P"):
            self.assertEqual(validate_pack_name(name), name)

    def test_build_publication_gate(self):
        # Stand in for the GPU pipeline so this also runs without NumPy on CI.
        cached = (SimpleNamespace(status="cached", seconds=0), object())
        skipped = (SimpleNamespace(status="skipped: flat", seconds=0), None)
        for first, second, error in (
            (OSError("broken texture"), cached, "Texture failures: 1"),
            (skipped, skipped, "No textures to pack"),
            (skipped, cached, None),
        ):
            pipeline = Mock()
            process = pipeline.Pipeline.return_value.process
            process.side_effect = [first, second, cached]
            argv = ["build", "--paks", "unused", "--model", "test", "--inventory", "unused", "--out", str(self.root)]
            with (
                self.subTest(error=error),
                patch.dict(sys.modules, {"rebirthtex.pipeline": pipeline}),
                patch("rebirthtex.game.Game"),
                patch("rebirthtex.__main__.select", return_value=["a", "b"]),
            ):
                if error:
                    with self.assertRaisesRegex(SystemExit, error):
                        main(argv)
                    pipeline.write_mod.assert_not_called()
                else:
                    main(argv)
                    pipeline.write_mod.assert_called_once()
                    self.assertEqual(list(pipeline.write_mod.call_args.args[2]), [("b", cached[1])])
                self.assertEqual(self.before, self.snapshot())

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
        original = iostore_writer._move_new
        for suffix in (".ucas", ".pak", ".utoc"):

            def fail(source, target, ext=suffix):
                if source.parent.name.startswith(".iostore-") and source.suffix == ext:
                    raise PermissionError("locked")
                return original(source, target)

            with (
                self.subTest(suffix=suffix),
                patch("subprocess.run", self.pack),
                patch.object(iostore_writer, "_move_new", fail),
                self.assertRaises(PermissionError),
            ):
                write_container(self.toc, 2, self.chunks, repak=Path("repak"))
            self.assertEqual(self.before, self.snapshot())

    def test_changed_during_staging(self):
        def chunks():
            self.toc.write_bytes(b"new arrival")
            yield from self.chunks

        with self.assertRaisesRegex(RuntimeError, "changed during staging"):
            write_container(self.toc, 2, chunks())
        self.assertEqual(self.snapshot(), {**self.before, self.toc.name: b"new arrival"})

    def test_arrival_during_install(self):
        original = iostore_writer._move_new

        def compete(source, target):
            if source.parent.name.startswith(".iostore-") and target == self.toc:
                target.write_bytes(b"other writer")
            original(source, target)

        with patch.object(iostore_writer, "_move_new", compete), self.assertRaises(FileExistsError):
            write_container(self.toc, 2, self.chunks)
        self.assertEqual(self.toc.read_bytes(), b"other writer")
        self.assertEqual((self.root / ".example.rollback/example.utoc").read_bytes(), self.before[self.toc.name])

    def test_replaced_member_during_rollback(self):
        original = iostore_writer._move_new
        data = self.toc.with_suffix(".ucas")

        def compete(source, target):
            if source.parent.name.startswith(".iostore-") and target == self.toc:
                data.write_bytes(b"competitor")
                raise PermissionError("locked")
            original(source, target)

        with patch.object(iostore_writer, "_move_new", compete), self.assertRaisesRegex(RuntimeError, "Competing"):
            write_container(self.toc, 2, self.chunks)
        self.assertEqual(data.read_bytes(), b"competitor")
        self.assertEqual((self.root / ".example.rollback/example.ucas").read_bytes(), self.before[data.name])

    def test_switch_lock_blocks_publish(self):
        with iostore_writer.pack_lock(self.root, "example"), self.assertRaises((OSError, RuntimeError)):
            write_container(self.toc, 2, self.chunks)
        self.assertEqual(self.snapshot(), self.before)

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
