"""Check the direct animation layout independently of the local capture files."""

import unittest

import numpy as np
from foliage_offsets import offsets
from foliage_refit import corners, orthographic, sunlight
from verify_foliage import fade, rotate


class OffsetTest(unittest.TestCase):
    def test_shadow_rays_from_receiver(self):
        points = np.array([[-8, -3, -10], [1, 2, 4]], dtype=float)
        q = np.array([0, 0, 1, 1], dtype=float) / np.sqrt(2)
        for sun in (np.array([0, 1, 0]), np.array([0, 0, 1])):
            ray = sunlight(points, q, sun, 5)[0, 2, 2]
            direction = ray[4:7]
            np.testing.assert_allclose(rotate(q[None, :], direction)[0], sun, atol=1e-6)
            along = (points - ray[:3]) @ direction
            self.assertTrue(np.all((along > 0) & (along < ray[7])))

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

    def test_rotation(self):
        q = np.array([[0, 0, 0, 1], [0, 0, 1, 0]], dtype=np.float32)
        np.testing.assert_array_equal(rotate(q, [2, 3, 4]), [[2, 3, 4], [-2, -3, 4]])

    def test_fade(self):
        # A point on axis at 5, one off axis, a distant one and one behind the eye.
        centres = np.array([[0, 0, 5], [3, 0, 4], [0, 0, 20], [0, 0, -1]], dtype=np.float32)
        forward = np.array([0, 0, 1], dtype=np.float32)
        np.testing.assert_allclose(fade(centres, forward, 1, 0, 0.1), [0.5, 0.68, 0, 1])

    def test_near_clip(self):
        centres = np.array([[3, 0, 2]], dtype=np.float32)
        np.testing.assert_allclose(fade(centres, np.array([0, 0, 1]), 2, 3, 0.25), [0.9])

    def test_reordered_meshlets(self):
        meshes = np.array([[3, 3, 1, 1], [3, 0, 1, 0]], dtype="<u4")
        triangles = np.array([2 + (1 << 10), (1 << 10) + (2 << 20)], dtype="<u4")
        vertices = np.arange(10, 16)
        np.testing.assert_array_equal(corners(meshes, triangles, vertices), [13, 14, 15, 12, 11, 10])
        triangles[0] = 3
        with self.assertRaisesRegex(ValueError, "outside meshlet"):
            corners(meshes, triangles, vertices)

    def test_independent_strips(self):
        positions = np.array([[-4, -2, 0], [4, 2, 8]], dtype="<f4")
        rays = orthographic(positions, 2, 16)
        np.testing.assert_array_equal(rays[1, :, :, 0] - rays[0, :, :, 0], np.full((16, 16), 8192))
        np.testing.assert_array_equal(rays[0, :, :, 1:], rays[1, :, :, 1:])
        positions[1, 0] = 8000
        with self.assertRaisesRegex(ValueError, "too large"):
            orthographic(positions, 2, 16)


if __name__ == "__main__":
    unittest.main()
