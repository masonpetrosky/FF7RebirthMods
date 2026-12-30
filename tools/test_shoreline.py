"""Synthetic controls for river waterline measurements."""

import unittest

import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
import shoreline


class ShorelineTest(unittest.TestCase):
    def test_inclusive_guide(self):
        image = np.arange(100).reshape(10, 10)
        band = shoreline.contact_band(image, [(2, 4), (4, 6), (6, 4)], 1)
        np.testing.assert_array_equal(band[1], [42, 53, 64, 55, 46])
        np.testing.assert_array_equal(band[0], band[1] - 10)
        for line in ([(3, 2), (3, 5)], [(1, 0), (2, 3)], [(2, 4), (10, 5)]):
            with self.assertRaises(ValueError):
                shoreline.contact_band(image, line, 1)

    def test_step_and_repeat_noise(self):
        old = np.zeros((35, 7))
        old[17:] = 2
        new = old * 0.5
        result = shoreline.river_metrics(old, old + 0.2, new, new - 0.4, old, new)
        np.testing.assert_allclose(result, [1.3, 0.4, 1, 2, 1, 2, 1])

    def test_registration(self):
        signal = np.random.default_rng(3).normal(size=(140, 200)).astype(np.float32)
        reference = cv2.GaussianBlur(signal, (9, 9), 2)
        sample = np.roll(reference, (1, -2), axis=(0, 1))
        np.testing.assert_allclose(shoreline.translation(reference, sample), [-2, 1], atol=0.1)


if __name__ == "__main__":
    unittest.main()
