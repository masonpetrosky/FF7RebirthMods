"""Check the direct animation layout independently of the local capture files."""

import tempfile
import unittest
from pathlib import Path

import numpy as np
from check_wind_log import check_map, corner_sums
from foliage_offsets import offsets
from foliage_refit import corners, cut_selection, orthographic, sunlight
from verify_foliage import fade, rotate
from wind_sharing import errors


class OffsetTest(unittest.TestCase):
    def test_shared_pose_thresholds(self):
        weights = np.array([[0, 0.124, 0.375, 0.625], [1, 0.126, 0.375, 0.625]])
        stats = errors(weights, 4, 10)
        self.assertEqual(stats["switches"], 2)
        self.assertEqual(stats["min_used"], 1)  # ties round to even, as in the shader
        self.assertEqual(stats["max_used"], 3)
        self.assertAlmostEqual(stats["error_cm"], 1.25)
        self.assertAlmostEqual(stats["step_error_cm"], 2.48)
        for invalid in (weights[:1], weights + 0.1, weights * np.nan):
            with self.assertRaises(ValueError):
                errors(invalid, 4, 10)

    def test_corner_order(self):
        part = np.array([[7, 15, 8], [41, 3, 14]], dtype="<u4")
        checks = corner_sums([part])
        self.assertEqual(checks, corner_sums([part[::-1]]))
        self.assertNotEqual(checks, corner_sums([part[:, ::-1]]))
        self.assertNotEqual(checks, corner_sums([part[:1], part[1:]]))
        self.assertNotEqual(checks, corner_sums([part[[1, 1]]]))

    def test_map_log_requires_both_inputs(self):
        log = (
            "Wind map at present 32 via base pass triangles 59935 checks 73100871 adf275f1 7e2c7c80 87cf80ca verified.\n"
            "Wind cache at present 51 state 2 sums 6851c445 80fac276 8b7e2135 triangles 50344 9591\n"
            "Wind clip retained at present 51."
        )
        check_map(log)
        first = log + "\nWind pose recorded at present 65 generation 8 region 0."
        repeated = first + "\nWind pose recorded at present 185 generation 10 region 1."
        check_map(repeated, pose=True)
        third = repeated.replace("region 1", "region 2")
        check_map(third, pose=True)
        with self.assertRaises(ValueError):
            check_map(third, pose=True, regions=2)
        for wrong in (
            log,
            first,
            repeated.replace("65 ", "45 "),
            repeated.replace("185 ", "65 "),
            repeated.replace("region 1", "region 3"),
            repeated + "\nWind pose recorded at present ?",
        ):
            with self.assertRaises(ValueError):
                check_map(wrong, pose=True)
        for wrong in (
            log.replace("59935", "59934"),
            log.replace("adf275f1", "adf275f2"),
            log.replace("verified", "rejected"),
            log.replace("state 2", "state 1"),
            log.replace("retained at present 51", "retained at present 52"),
            log.split("\n", 1)[1],
        ):
            with self.assertRaises(ValueError):
                check_map(wrong)

    def test_complete_cut(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            primitive = np.zeros(36, "<u4")
            primitive[:2] = [1, 1]
            primitive.tofile(folder / "g2_primitive_infos.bin")
            info = np.zeros((2, 28), "<u4")
            info[1, 0] = 17
            info.tofile(folder / "g2_mesh_infos.bin")
            np.zeros((2, 17), "<f4").tofile(folder / "g2_cull_data.bin")
            path = folder / "g2_expected.bin"
            np.array([2, 1, 0, 1, 1], "<u4").tofile(path)
            meshes = np.array([[3, 0, 1, 0], [3, 3, 1, 1]], "<u4")
            vertices = np.array([0, 1, 2, 2, 0, 1], "<u4")
            packed = np.array([0, 1 << 10 | 2 << 20], "<u4")
            pos = np.zeros((3, 3), "<f4")

            def runs():
                return cut_selection(folder, 2, primitive.tobytes(), 0, meshes, vertices, packed, pos)

            ((material, indices),) = runs()
            self.assertEqual(material, 17)
            np.testing.assert_array_equal(indices, [2, 0, 1])
            pos[2, 1] = 21
            with self.assertRaisesRegex(ValueError, "bounds"):
                runs()
            pos[2, 1] = 0
            for invalid in ([2, 1, 0, 1], [2, 1, 0, 2, 1, 1], [2, 1, 0, 1, 2], [2, 1, 0, 1, 1, 0]):
                np.array(invalid, "<u4").tofile(path)
                with self.assertRaises(ValueError):
                    runs()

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
