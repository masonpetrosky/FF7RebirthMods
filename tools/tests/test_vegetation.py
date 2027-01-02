"""Synthetic checks for the foliage depth survey and encoded HDR luma."""

import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import numpy as np
from measurements import vegetation_depth as depth
from measurements import vegetation_motion as motion


class VegetationTest(unittest.TestCase):
    def test_animated_hits(self):
        data = np.array([[[10, 10, 10, 0], [20, 10, 20, 0], [-1, 10, -1, 0]]], dtype="<f4")
        flags = data[..., 3].view("<u4")
        flags[0] = [1 << 21, 6 << 21, (3 << 24) | 0x130000]
        result = depth.native_counts(data)
        self.assertEqual((result["wind_hits"], result["wind_match"], result["wind_sun_hits"]), (2, 1, 1))
        self.assertEqual(result["tested"], 0)
        for invalid in [7 << 21, 1 << 21, 1 << 24, (7 << 24) | 0x130000]:
            flags[0, 2] = invalid
            with self.assertRaisesRegex(ValueError, "invalid animated foliage hit"):
                depth.native_counts(data)

    def test_native_grass_dump(self):
        # Keep misses, rejected candidates, guard fallbacks and untagged controls separate.
        data = np.array(
            [[[80, 100, 100, 0], [100, 100, -1, 0], [-1, 100, 100, 0], [100, 100, 100, 0], [30, -1, -1, 0]]],
            dtype="<f4",
        )
        flags = data[..., 3].view("<u4")
        flags[0, :4] = [0x120201, 0x110802, 4, 128]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "leaf_4.bin").write_bytes(struct.pack("<II", 5, 1) + data.tobytes())
            result = depth.summarize(path, 4, 4, None, native=True)
        self.assertEqual((result["active"], result["tested"], result["guarded"]), (4, 3, 1))
        self.assertEqual((result["packed_match"], result["native_match"]), (1, 2))
        self.assertEqual((result["gained"], result["lost"]), (2, 1))
        self.assertEqual((result["sun_new_blocker"], result["sun_now_clear"]), (1, 1))
        flags[0, 0] = 0x120200
        with self.assertRaisesRegex(ValueError, "camera hit changed"):
            depth.native_counts(data)
        flags[0, 0] = 0x120001
        with self.assertRaisesRegex(ValueError, "sun visibility changed"):
            depth.native_counts(data)
        flags[0, 0] = 0x20201
        with self.assertRaisesRegex(ValueError, "without a valid"):
            depth.native_counts(data)
        flags[0, 0] = 0x80000000
        with self.assertRaisesRegex(ValueError, "unexpected vegetation flags"):
            depth.native_counts(data)

    def test_paired_native_checks(self):
        # First candidate disappears, second appears. Omit changed visible depth and an untagged control.
        left = np.array([[[80, 100, 80, 0], [100, 100, 100, 0], [75, 100, 75, 0], [100, 100, 100, 0]]], dtype="<f4")
        right = np.array([[[100, 100, 100, 0], [-1, 100, -1, 0], [75, 75, 75, 0], [100, 100, 100, 0]]], dtype="<f4")
        left[..., 3].view("<u4")[0, [0, 2]] = 2
        right[..., 3].view("<u4")[0, 1] = 4
        result = depth.paired_counts(left, right)
        self.assertEqual((result["stable"], result["tested"]), (3, 2))
        self.assertEqual((result["before_near"], result["after_near"]), (1, 0))
        self.assertEqual((result["gained"], result["lost"]), (1, 1))
        with self.assertRaisesRegex(ValueError, "sizes differ"):
            depth.paired_counts(left, right[:, :1])

    def test_wall_alignment(self):
        image = np.random.default_rng(52).normal(size=(740, 1300)).astype(np.float32)
        moved = np.roll(image, (8, -42), axis=(0, 1))
        self.assertEqual(motion.match_wall(image, moved)[:2], (-42, 8))
        with self.assertRaises(ValueError):
            motion.match_wall(image, np.roll(image, 100, axis=1))

    def test_wall_strips(self):
        seconds = np.arange(80) * 0.1
        sway = 3 * np.sin(seconds * (2 * np.pi / motion.WALL_PERIOD))
        y, x = np.indices((220, 350))
        offset = x - 23 - y + sway[:, None, None]
        for width in (1, 16):
            patch = 80 + 40 * np.clip(0.5 + offset / width, 0, 1)
            np.testing.assert_allclose(motion.edge_sway(seconds, patch), 3, atol=1e-5)
        with self.assertRaises(ValueError):
            motion.edge_sway(seconds, -patch)

    def test_cycle_direction(self):
        seconds = np.linspace(0, 1, 80) ** 1.2 * 6
        phase = seconds * (2 * np.pi / motion.WALL_PERIOD)
        images = np.column_stack((np.cos(phase), np.sin(phase)))
        wave = motion.cycle(seconds, 50 + images)
        np.testing.assert_allclose(wave, [1, 1j], atol=1e-12)
        np.testing.assert_allclose(motion.agreement(wave, 2j * wave), [1, 0], atol=1e-12)
        np.testing.assert_allclose(motion.agreement(wave, wave.conjugate()), [0, 1], atol=1e-12)
        self.assertEqual(motion.agreement(wave, wave * 0), (0, 0))
        with self.assertRaises(ValueError):
            motion.cycle(seconds / 4, images)
        with self.assertRaises(ValueError):
            motion.cycle(np.arange(80) * motion.WALL_PERIOD, images)

    def test_depth_classes(self):
        data = np.array(
            [
                [-1, -1, -1, 0],
                [12, -1, 15, 14],
                [-1, 12, -1, 0],
                [98, 100, 98, 22],
                [102, 100, -1, 2],
                [101, 100, 100, 6],
            ],
            dtype=np.float32,
        )
        records = {}
        row = depth.counts(data, records)
        for key in ("both_sky", "ray_only", "game_only", "near", "far", "match"):
            self.assertEqual(row[key], 1)
        self.assertEqual(row["masked"], 3)
        self.assertEqual(row["masked_match"], 1)
        self.assertEqual(row["masked_cast"], 2)
        self.assertEqual(records, {14: {"ray_only": 1}, 22: {"near": 1}, 2: {"far": 1}, 6: {"match": 1}})

    def test_reject_alternate_depth_channels(self):
        for caster, record in ((-100, 6), (0, 6), (-1, -255)):
            with self.assertRaisesRegex(ValueError, "diagnostic channels"):
                depth.counts(np.array([[100, 100, caster, record]]))

    def test_sky_crossings(self):
        old = np.array([[10, -1], [-1, -1], [10, 12], [10, 12]])
        new = np.array([[-1, 10], [10, 12], [-1, 12], [10, 15]])
        self.assertEqual(depth.transitions(old, new), dict(pairs=4, ray_flip=3, game_flip=2, together=1, opposite=1))

    def test_depth_steps(self):
        old = np.array([[100, 100]] * 5 + [[-1, 100], [100, 0]], dtype=np.float32)
        new = np.array([[101, 101], [102, 102], [100, 98], [98, 102], [98, 100], [110, 110], [110, 110]])
        expected = dict(surface_pairs=5, ray_step=3, game_step=3, step_together=1, step_opposite=1)
        self.assertEqual(depth.depth_steps(old, new), expected)
        self.assertEqual(depth.depth_steps(new, old), expected)
        self.assertEqual(depth.depth_steps(old[-2:], new[-2:])["surface_pairs"], 0)

    def test_aggregate(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for index in (1, 2, 3):
                data = struct.pack("<II8f", 2, 1, 5, 5, 5, 2, 12, -1 if index == 2 else 12, 12, 14)
                (root / f"check_{index}.bin").write_bytes(data)
            records = {}
            stats = depth.summarize(root, 1, 3, (1, 0, 2, 1), records)
            self.assertEqual(records, {14: {"match": 2, "ray_only": 1}})
            self.assertEqual(stats["samples"], 3)
            self.assertEqual(stats["pairs"], 2)
            self.assertEqual(stats["game_flip"], 2)
            self.assertEqual(stats["ray_flip"], 0)
            self.assertEqual(stats["surface_pairs"], 0)
            with self.assertRaises(ValueError):
                depth.summarize(root, 1, 1, (1, 0, 3, 1))
            (root / "check_2.bin").write_bytes(data[:-1])
            with self.assertRaises(ValueError):
                depth.summarize(root, 1, 3, None)

    def test_10bit_channels_and_alpha(self):
        pixels = np.array([0, 1023, 1023 << 10, 1023 << 20, (1 << 30) - 1, 3 << 30], dtype="<u4")
        np.testing.assert_array_equal(motion.pq_luma(pixels), [0, 67, 173, 15, 255, 0])


if __name__ == "__main__":
    unittest.main()
