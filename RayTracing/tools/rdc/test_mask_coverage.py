"""Run with the shared analysis Python."""

import unittest

import mask_coverage as masks
import numpy as np


class CoverageTest(unittest.TestCase):
    def test_mip_selection(self):
        self.assertEqual(masks.level(2048, 1, 12), (512, 1, 2))
        self.assertEqual(masks.level(6, 513, 4), (3, 256, 1))
        self.assertEqual(masks.level(2048, 1024, 2), (1024, 512, 1))
        with self.assertRaises(ValueError):
            masks.level(0, 1, 1)

    def test_cutoffs(self):
        values = np.array([[101, 102, 121, 122, 127, 128, 133, 134]], dtype=np.uint8)
        stats = masks.compare(values, values)
        self.assertEqual(stats["extra40"], 4 / 8)
        self.assertEqual(stats["ray50"], 3 / 8)
        self.assertEqual(stats["near50"], 4 / 8)
        self.assertEqual(stats["lost"] + stats["added"], 0)

    def test_equal_totals_can_hide_shape_changes(self):
        full = np.array([[0, 255, 0, 255], [0, 255, 0, 255]])
        stats = masks.compare(full, np.array([[255, 0]]))
        self.assertEqual(stats["full50"], stats["ray50"])
        self.assertEqual(stats["lost"], 0.25)
        self.assertEqual(stats["added"], 0.25)

    def test_odd_width_samples_centres(self):
        stats = masks.compare(np.array([[0, 255, 255]]), np.array([[0, 255]]))
        self.assertEqual(stats["lost"] + stats["added"], 0)


if __name__ == "__main__":
    unittest.main()
