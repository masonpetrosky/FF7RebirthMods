"""Offline checks of the held hair measurement. Run with the analysis Python."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split

import numpy as np
from measurements import hair_detail as hair


class HairDetailTest(unittest.TestCase):
    def test_structure_and_flicker(self):
        y, x = np.indices((48, 64))
        ref = (50 + (x % 10) * 6 + (y % 4) * 4).astype(np.float32)
        mask = np.ones_like(ref, dtype=bool)
        exact = hair.measure(ref, np.stack([ref] * 3), mask)
        self.assertEqual(exact["error"], 0)
        self.assertEqual(exact["flicker"], 0)
        self.assertEqual(exact["lock_contrast"], 1)
        soft = hair.measure(ref, np.stack([hair.blur(ref, 2)] * 3), mask)
        self.assertGreater(soft["detail_error"], 0)
        contrast = soft["fine_contrast"]
        assert contrast is not None
        self.assertLess(contrast, 1)
        flash = hair.measure(ref, np.stack([ref - 4, ref + 8, ref - 4]), mask)
        self.assertEqual(flash["error"], 0)
        self.assertGreater(flash["flicker"], 0)
        with self.assertRaises(ValueError):
            hair.measure(ref, np.stack([ref] * 3), ~mask)

    def test_equal_linear_weight_and_rejections(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            box = (20, 30, 26, 34)
            mask = np.ones((4, 6), dtype=bool)
            levels = []
            for i, step in enumerate([f"cut{n}" for n in range(5, 80, 10)] + ["view"]):
                count = 3 + i
                meta = dict(
                    width=8,
                    height=4,
                    bytes_per_pixel=4,
                    dxgi_format=24,
                    color_space="hdr10_pq",
                    frames=count,
                    every=2,
                    scale=1,
                    cuts=0,
                    crop=[18, 30, 26, 34],
                )
                (folder / f"{step}.json").write_text(json.dumps(meta))
                ticks = "".join(f"{j} {j * 10} clock 0\n" for j in range(count))
                (folder / f"{step}.times.txt").write_text(ticks)
                # Equal numbers of dark and bright holds, with unequal frame counts.
                pq = 320 if i < 4 else 640
                packed = np.full((count, 4, 8), pq * 0x100401, dtype="<u4")
                packed[:, :, :2] = 0
                packed.tofile(folder / f"{step}.raw")
                frames, _ = hair.samples(folder, step, box)
                levels.append(frames[0, 0, 0])
                self.assertTrue(np.all(frames == levels[-1]))

            row = next(hair.compare(folder, box, "cut", ["view"], mask))
            reference = hair.film.pq_encode((levels[0] + levels[4]) / 2)
            expected = (hair.film.pq_encode(levels[-1]) - reference) * 10000
            self.assertAlmostEqual(row["error"], expected, delta=0.1)
            self.assertIsNone(row["fine_contrast"])
            with self.assertRaises(ValueError):
                hair.samples(folder, "view", box, every=1)
            with self.assertRaises(ValueError):
                hair.samples(folder, "view", (17, 31, 26, 34))
            ticks = (folder / "view.times.txt").read_text()
            (folder / "view.times.txt").write_text(ticks.replace("clock 0", "clock 1", 1))
            with self.assertRaises(ValueError):
                hair.samples(folder, "view", box)
            (folder / "view.times.txt").write_text(ticks)
            (folder / "view.raw").write_bytes(b"partial")
            with self.assertRaises(ValueError):
                hair.samples(folder, "view", box)


if __name__ == "__main__":
    unittest.main()
