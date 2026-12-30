"""Verify the historical replay selection without a GPU or private exports."""

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import replay_capture_set as replay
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

    def test_sun_reference_requires_light_in_the_visibility_channel(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "attenuation.bin"
            path.write_bytes(bytes([255, 255, 249, 255]) * 100_001)
            with self.assertRaisesRegex(ValueError, "only 0 fully lit"):
                check_sun_reference(path)
            path.write_bytes(bytes([0, 0, 250, 0]) * 100_001)
            check_sun_reference(path)

    def test_unknown_mapping_cannot_reduce_coverage(self):
        with patch.dict(replay.ARCHIVE_REPLAYS):
            del replay.ARCHIVE_REPLAYS["cut"]
            with self.assertRaises(ValueError):
                replay.archive_commands(self.root, self.log, self.commands)
        del self.commands["kalm.stream"]
        with self.assertRaises(KeyError):
            replay.archive_commands(self.root, self.log, self.commands)
