"""Verify the historical replay selection without a GPU or private exports."""

import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import replay_capture_set as replay
import replay_scene
from replay_scene import check_sun_reference


class ArchiveReplays(unittest.TestCase):
    def setUp(self):
        self.root = Path("exports")
        self.log = Path("results")
        self.commands = (
            dict(replay.cpu_checks(self.root))
            | dict(replay.gpu_checks(self.root))
            | dict(replay.scene_checks(self.root, self.log))
        )

    def test_archive_selection(self):
        commands = replay.archive_commands(self.root, self.log, self.commands)
        self.assertEqual(set(commands), set(replay.ARCHIVE_REPLAYS.values()) - {None})
        for name, params in commands.items():
            if name not in {"pass", "view_layout"}:
                self.assertIn("--gbv", params, name)
        self.assertIn("--shadow-draws", commands["street.sun_shadow"])
        self.assertIn("--compare-only", commands["ship.local_shadow"])
        self.assertIn("--rays", commands["kalm.stream"])
        self.assertIn("--split-list", commands["street.masked_split"])
        self.assertIn("direct_light", commands["ship.direct_hlsl"])
        self.assertIn("direct_light_hlsl", commands["ship.direct_hlsl"])

    def test_batch_planes(self):
        for key in ("ship.direct_hlsl", "kalm.direct_quality", "ship.direct_performance"):
            self.assertIn("--temporary-planes", self.commands[key])
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            saved = root / "direct_sun.f32"
            saved.write_bytes(b"older")
            args = SimpleNamespace(
                log=root, prefix=root, temporary_planes=True, tests=["direct_light", "direct_light_hlsl"]
            )
            for status in (0, 1):
                with patch.object(replay_scene, "Scene") as scene, patch.object(replay_scene.subprocess, "run") as run:
                    scene.return_value.arguments.side_effect = lambda name: [name]

                    def execute(cmd, status=status, **kwargs):
                        output = scene.call_args.args[1] / "direct_sun.f32"
                        if cmd[0] == "direct_light":
                            output.write_bytes(b"current")
                        else:
                            self.assertEqual(output.read_bytes(), b"current")
                        return SimpleNamespace(returncode=status)

                    run.side_effect = execute
                    self.assertEqual(replay_scene.run_scene(args), status)
                    self.assertEqual(run.call_count, 1 if status else 2)
                    self.assertFalse(scene.call_args.args[1].exists())
                    self.assertEqual(saved.read_bytes(), b"older")

    def test_lamp_manifest_follows_plane_prefix(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            patterns = root / "source_textures"
            patterns.mkdir()
            lamp = patterns / "2_401.exr"
            lamp.touch()
            lamp.with_suffix(".txt").write_text("64 64 BC6_UFLOAT")
            scene = replay_scene.Scene.__new__(replay_scene.Scene)
            scene.args = SimpleNamespace(log=root, textured=2)
            scene.suns, scene.lamps = [3], [4]
            scene.lights = scene.units = scene.light_draws = root
            scene.radial = [{"eid": 1, "ps": "plain"}, {"eid": 2, "ps": "pattern", "source_texture": 401}]
            planes = root / "planes"
            planes.mkdir()
            for directory in (planes, root):
                scene.direct_prefix = directory / "direct"
                prefix = scene.lamp_dumps()[0]
                manifest = Path(prefix + "_sources.txt")
                self.assertEqual(manifest.read_text(encoding="utf-8"), f"2 {lamp.with_suffix('.bin')}\n")
                self.assertTrue((root / "lighting.json").is_file())
                # A later legacy input at the same prefix has only one pattern.
                del scene.radial[1]["source_texture"]
                scene.lamp_dumps()
                self.assertFalse(manifest.exists())
                scene.radial[1]["source_texture"] = 401

    def test_sun_reference_requires_light_in_the_visibility_channel(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "attenuation.bin"
            path.write_bytes(bytes([255, 255, 249, 255]) * 100_001)
            with self.assertRaisesRegex(ValueError, "only 0 fully lit"):
                check_sun_reference(path)
            path.write_bytes(bytes([0, 0, 250, 0]) * 100_001)
            check_sun_reference(path)

    def test_unknown_mapping_cannot_reduce_coverage(self):
        self.assertIn("cut", replay.ARCHIVE_REPLAYS)
        del self.commands["kalm.stream"]
        with self.assertRaises(KeyError):
            replay.archive_commands(self.root, self.log, self.commands)
