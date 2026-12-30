"""Check the direct animation layout independently of the local capture files."""

import unittest

import numpy as np
from foliage_offsets import offsets


class OffsetTest(unittest.TestCase):
    def setUp(self):
        self.samples = np.full((3, 2, 8), 100, dtype="<f2")
        self.samples[:, 1, :3] = [[0, 4, -2], [8, 2, 0], [4, 6, -4]]
        self.blob = bytes(16) + self.samples.tobytes()

    def test_centres_interpolation_and_wrap(self):
        for phase, xyz in [(0.5, [0, 4, -2]), (1, [4, 3, -1]), (1.5, [8, 2, 0]), (3, [2, 5, -3]), (3.5, [0, 4, -2])]:
            actual = offsets(self.blob, 16, 3, 2, np.array([1]), phase)
            np.testing.assert_array_equal(actual, [xyz])

    def test_invalid_data(self):
        for index in [-1, 2]:
            with self.assertRaises(ValueError):
                offsets(self.blob, 16, 3, 2, np.array([index]), 0)
        with self.assertRaises(ValueError):
            offsets(self.blob[:-1], 16, 3, 2, np.array([0]), 1)


if __name__ == "__main__":
    unittest.main()
