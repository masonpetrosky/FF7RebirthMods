"""Separate a screen-locked grid from changing patches and exposure."""

import json
import tempfile
import unittest
from pathlib import Path

import numpy as np
from kalm_stability import grid_percent, patch_noise, read_box


class KalmStabilityTest(unittest.TestCase):
    def test_static_grid_and_moving_grain(self):
        y, x = np.mgrid[:112, :432]
        for fx, fy in [(1, 1), (1, -1), (2, 0), (0, 2)]:
            with self.subTest(fx=fx, fy=fy):
                grid = np.cos(2 * np.pi * (fx * x + fy * y) / 8 + 0.4)
                held = np.stack([10 + grid] * 8)
                self.assertAlmostEqual(grid_percent(held), 10 / np.sqrt(2), delta=0.05)
                self.assertAlmostEqual(patch_noise(held), 0)
                self.assertAlmostEqual(grid_percent(np.stack([10 + grid, 10 - grid])), 0)

    def test_block_noise_ignores_uniform_shifts(self):
        patches = np.ones((16, 32))
        patches[:, 16:] = -1
        images = np.stack([14 + patches, 26 - patches])
        self.assertAlmostEqual(patch_noise(images), 1)
        self.assertAlmostEqual(patch_noise(images * 0 + np.array([14, 26])[:, None, None]), 0)

    def test_capture_requires_the_whole_step(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            desc = dict(
                name="held",
                frames=32,
                width=432,
                height=112,
                dxgi_format=24,
                bytes_per_pixel=4,
                color_space="hdr10_pq",
                crop=[3200, 682, 3632, 794],
                every=1,
                scale=1,
            )
            (folder / "held.json").write_text(json.dumps(desc), encoding="utf-8")
            times = folder / "held.times.txt"
            times.write_text("".join(f"{i} {i + 1} 0 0\n" for i in range(32)), encoding="utf-8")
            raw = folder / "held.raw"
            pixels = np.arange(32 * 112 * 432, dtype="<u4").reshape(32, 112, 432)
            pixels.tofile(raw)
            full = read_box(folder, "held", "grid")
            self.assertEqual(full.shape, pixels.shape)
            np.testing.assert_array_equal(read_box(folder, "held", (3212, 700, 3244, 724)), full[:, 18:42, 12:44])
            for width in (0, 8, 17, -16):
                with self.assertRaisesRegex(ValueError, "whole 8-pixel blocks"):
                    read_box(folder, "held", (3220, 700, 3220 + width, 724))
            with self.assertRaisesRegex(ValueError, "does not cover"):
                read_box(folder, "held", "hair")
            pixels[:-1].tofile(raw)
            with self.assertRaisesRegex(ValueError, "incomplete"):
                read_box(folder, "held", "grid")
            pixels[1] = pixels[0]
            pixels.tofile(raw)
            with self.assertRaisesRegex(ValueError, "repeated"):
                read_box(folder, "held", "grid")
            times.write_text("".join(f"{i} {i + 1} 0 {i // 16}\n" for i in range(32)), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "cuts"):
                read_box(folder, "held", "grid")


if __name__ == "__main__":
    unittest.main()
