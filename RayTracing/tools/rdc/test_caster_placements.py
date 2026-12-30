"""Check the sunlight blocker dump reader without game assets."""

import io
import struct
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

import numpy as np
from caster_placements import read, report


class CasterTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.path = Path(folder.name) / "caster_3.bin"
        self.image = np.zeros((270, 480, 4), dtype="<f4")
        self.box = (940, 235, 1290, 455)

    def write(self):
        self.path.write_bytes(struct.pack("<II", 480, 270) + self.image.tobytes())

    def test_box_and_ambiguous_placement(self):
        self.image[29, 117] = (219018, -112915, -329, 86)
        self.image[30, 117] = (219018, -112915, -329, 2)
        self.image[31, 117, 3] = -1
        self.image[30, 116, 3] = 6  # outside
        self.write()
        data = read(self.path, self.box)
        positions = np.array([[219018, -112915, -329], [219018.03, -112915, -329], [219019, -112915, -329]])
        with redirect_stdout(io.StringIO()) as out:
            report(data, positions, np.array([3, 4, 5]))
        text = out.getvalue()
        self.assertIn("1232 samples, 1 unavailable, 1229 clear, 2 blocked", text)
        self.assertIn("2 hits (1 masked)", text)
        self.assertIn("point 0 prefab 3, point 1 prefab 4", text)
        self.assertNotIn("prefab 5", text)

    def test_bad_data(self):
        for value in (np.nan, -2, 0.25):
            self.image[32, 121, 3] = value
            self.write()
            with self.assertRaises(ValueError):
                read(self.path, self.box)
        for raw in (b"", struct.pack("<II", 480, 270)):
            self.path.write_bytes(raw)
            with self.assertRaises(ValueError):
                read(self.path, self.box)

    def test_reject_depth_dump_and_empty_box(self):
        self.write()
        with self.assertRaises(ValueError):
            read(self.path.with_name("check_3.bin"), self.box)
        with self.assertRaises(ValueError):
            read(self.path, (0, 0, 1, 1))


if __name__ == "__main__":
    unittest.main()
