"""Offline checks for marker_motion.py. Run with the shared analysis Python."""

import unittest

import numpy as np
from marker_motion import markers, midpoint, pairs


def slate(*centres):
    ui = np.zeros((230, 320, 4), dtype=np.uint8)
    alpha = ui[:, :, 3]
    alpha.fill(255)
    yy, xx = np.ogrid[:230, :320]
    for x, y in centres:
        alpha[np.abs(xx - x) + np.abs(yy - y) <= 22] = 0
        alpha[y + 28 : y + 34, x - 3 : x + 3] = 0
        alpha[y + 33 : y + 130, x - 1 : x + 1] = 0
    return ui


class MotionTest(unittest.TestCase):
    def test_overlapping_diamonds(self):
        left = [(55, 60), (77, 76), (220, 60)]
        right = [(x + 10, y) for x, y in left]
        first, last = markers(slate(*left)), markers(slate(*right))
        self.assertCountEqual(first, left)
        self.assertCountEqual(list(pairs(first, last)), list(zip(left, right, strict=True)))
        self.assertEqual(midpoint(left[0], right[0]), (60, 60))

    def test_missing_and_ambiguous(self):
        a, b, c = (55, 60), (77, 76), (220, 60)
        self.assertEqual(list(pairs([a], [])), [])
        self.assertEqual(list(pairs([a, b], [a])), [])
        self.assertEqual(list(pairs([a, b, c], [a, c])), [(c, c), (a, a)])
        self.assertEqual(list(pairs([a], [c])), [])

    def test_nonmarkers(self):
        ui = slate()
        ui[80:160, 95:101, 3] = 0
        ui[25:75, 73:123, 3] = 0
        self.assertEqual(markers(ui), [])
        self.assertEqual(markers(slate((8, 60))), [])


if __name__ == "__main__":
    unittest.main()
