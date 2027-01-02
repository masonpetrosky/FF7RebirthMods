"""Synthetic per-region build histories and stationary windows."""

import unittest
from pathlib import Path

from check_wind_log import SCENE_REGIONS, check_refits, stationary


def completion(region, generation, builds, refits):
    return f"Wind completed region {region} generation {generation} builds {builds} refits {refits}.\n"


class WindLogTest(unittest.TestCase):
    def test_default_matches_renderer(self):
        header = Path(__file__).resolve().parents[2] / "src/capture/capture_internal.hpp"
        self.assertRegex(header.read_text(encoding="utf-8"), rf"\bkSceneRegions\s*=\s*{SCENE_REGIONS}\b")

    def test_current_build_requires_all_three_regions(self):
        pair = "".join(completion(region, 5, 1, refits) for refits in (0, 1) for region in (0, 1))
        first = pair + completion(2, 5, 1, 0)
        complete = first + completion(2, 5, 1, 1)
        check_refits(complete)
        for bad in (pair, first, complete + completion(3, 5, 1, 0), complete + completion(2, 6, 1, 60)):
            with self.assertRaises(ValueError):
                check_refits(bad)

    def test_two_regions_and_new_generation(self):
        first = completion(0, 5, 1, 0) + completion(1, 5, 1, 0)
        updates = completion(0, 5, 1, 1) + completion(1, 5, 1, 1)
        sequence = first + updates + completion(1, 5, 1, 60) + completion(1, 7, 2, 83)
        check_refits(sequence + completion(1, 7, 2, 120), regions=2)
        for bad in (
            "",
            updates,
            first + completion(0, 5, 1, 1),
            sequence + completion(1, 7, 2, 60),
            sequence + completion(1, 7, 2, 180),
            sequence + completion(1, 8, 2, 120),
            sequence + completion(1, 8, 4, 120),
            sequence + completion(2, 5, 1, 0),
            sequence + "Wind completed region ?",
        ):
            with self.assertRaises(ValueError):
                check_refits(bad, regions=2)

    def test_holds_exclude_capture_and_settling(self):
        window = (
            "Frame spikes: 0 of 46 (the slowest present 26.0 ms, the mean 22.0).\n"
            "Camera at 10 -20 30, heading -30.0, pitch -10.0.\n"
            "GPU time of our work: 8.0 ms a present (surveys, scenes at the light draws 2.0, etc).\n"
            "The environment in the scenes: the last read back held 13 of the 13 control points\n"
        )
        film = "Frame capture started:" + window * 10 + "Capture done:"
        log = window * 7 + film + window * 8
        rows = list(stationary(log))
        self.assertEqual([len(points) for _, _, points in rows], [4, 5])
        self.assertEqual(rows[0][1][0].tolist(), [2, 8, 22, 26])
        self.assertEqual(list(stationary(window * 4 + "Frame spikes: gap" + window * 4 + film)), [])
        for bad in (log * 2, window, log.replace("held 13", "held 12")):
            with self.assertRaises(ValueError):
                list(stationary(bad))


if __name__ == "__main__":
    unittest.main()
