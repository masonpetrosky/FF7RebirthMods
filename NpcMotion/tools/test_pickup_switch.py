"""Rate changes and missing pickup art in small synthetic HDR10 crops."""

import unittest

import numpy as np
from pickup_switch import groups, measure


def metadata(*rates):
    return np.array([(p, n, 3, 3) for n in rates for p in range(n)], dtype="<u4")


class SwitchTest(unittest.TestCase):
    def test_partial_groups_and_all_rates(self):
        rows = metadata(2, 3, 4, 5, 6, 2)[1:-1] | 0xC0000000
        self.assertEqual(groups(rows), [(0, 3), (3, 7), (7, 12), (12, 18)])

    def test_reject_bad_runs(self):
        rows = metadata(4, 2)
        for column, value in ((0, 2), (1, 3), (2, 1), (3, 2)):
            bad = rows.copy()
            bad[1, column] = value
            with self.assertRaises(ValueError):
                groups(bad)
        for bad in (rows[:4], metadata(1, 2), metadata(2, 7), rows[[0, 1, 3, 4, 5]]):
            with self.assertRaises(ValueError):
                groups(bad)

    def test_stem_and_icon_are_independent(self):
        rows = metadata(2, 4)
        pictures = np.zeros((len(rows), 400, 360), dtype="<u4")
        times = np.arange(len(rows)) / 90
        heights = (96, 113, 133)
        for i, frame in enumerate(pictures):
            for x, y in zip((50, 165, 280), heights, strict=True):
                frame[166:235, x + i] = 0xFFFFFFFF
                frame[y - 6 : y + 7, x + i - 5 : x + i + 6] = 0xFFFFFFFF
        pictures[2, :160, :110] = 0
        positions, scores, errors = measure(pictures, rows, times, heights)
        np.testing.assert_array_equal(positions[:, 0], np.arange(50, 56))
        self.assertEqual(scores[2, 0], 0)
        self.assertGreater(scores[:, 1:].min(), 0.99)
        self.assertEqual(errors.shape, (3, 3))
        self.assertEqual(errors.max(), 0)
        pictures[3, 166:, :110] = 0
        with self.assertRaisesRegex(ValueError, "picture 3"):
            measure(pictures, rows, times, heights)

    def test_gold_leaf_swap_between_native_pictures(self):
        rows = metadata(3, 3)
        pictures = np.zeros((len(rows), 400, 360), dtype="<u4")
        times = np.arange(len(rows)) / 90
        for x in (50, 165, 280):
            pictures[:, 166:235, x] = 0xFFFFFFFF
            pictures[:, 90:111, x - 10 : x + 11] = 500 | (400 << 10) | ((300 if x == 280 else 500) << 20)
        measure(pictures, rows, times, (100,) * 3, gold_right=True)
        pictures[3, :150, 40:61], pictures[3, :150, 270:291] = (
            pictures[3, :150, 270:291].copy(),
            pictures[3, :150, 40:61].copy(),
        )
        with self.assertRaisesRegex(ValueError, "picture 3, pickup 1"):
            measure(pictures, rows, times, (100,) * 3, gold_right=True)


if __name__ == "__main__":
    unittest.main()
