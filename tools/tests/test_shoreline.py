"""Synthetic controls for river waterline measurements."""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
from measurements import shoreline, water_cost, water_motion


class ShorelineTest(unittest.TestCase):
    def test_toggle_windows(self):
        lines = []
        for i, step in enumerate(shoreline.toggle_sequence().split(";"), 1):
            name = step.split(":")[0]
            mode = "PathIndirect" if "path_traced=1" in step else "RR"
            passes = 51 if mode == "PathIndirect" or "reflections=1" in step else 0
            lines.extend(
                [
                    f"Frame capture step {i}/15: {name} (8 frames, settle 380)",
                    "Ambient light ours (RR)",
                    "Water reflections: draws 50, passes 21, skipped 0",
                    "Frame capture step written: previous",
                    f"Ambient light ours ({mode})",
                    f"Water reflections: draws 51, passes {passes}, skipped 0",
                ]
            )
        log = "\n".join([*lines, "Capture done: 120 frames (15 steps)"])
        shoreline.check_toggle_log(log)
        for bad in (
            log.replace("PathIndirect", "RR"),
            log.replace("passes 51", "passes 0"),
            log.replace("back0lit", "rt0lit"),
            log.replace("draws 51", "draws 0"),
        ):
            with self.assertRaises(ValueError):
                shoreline.check_toggle_log(bad)

    def test_cliff_travel(self):
        x = np.arange(630, 1180, 16)
        np.testing.assert_allclose(water_motion.matched_steps(x, x * 0.001), np.full(26, 0.02))
        for bad in (x[1:], x[::-1], np.delete(x, 9)):
            with self.assertRaises(ValueError):
                water_motion.matched_steps(bad, bad * 0.001)

    def test_compact_turns(self):
        seq = water_motion.sequence(water_motion.COMPACT)
        self.assertLess(len(seq), 2048)
        steps = seq.split(";")
        self.assertEqual(len(steps), 8)
        for index, (name, setting) in enumerate(water_motion.COMPACT.items()):
            hold, turn = steps[2 * index : 2 * index + 2]
            self.assertTrue(hold.startswith(f"hold_{name}:2:340:"))
            self.assertTrue(hold.endswith(water_motion.STABILITY["live"] if name == "frozen" else setting))
            self.assertTrue(turn.startswith(f"{name}:96:2:every=2,"))
            self.assertTrue(turn.endswith(setting))

    def test_factorial_cost(self):
        order = water_cost.ORDER
        expected = set("abcd")
        self.assertTrue(all(set(row) == expected for row in order))
        self.assertTrue(all(set(column) == expected for column in zip(*order, strict=True)))
        self.assertEqual(len({row[i : i + 2] for row in order for i in range(3)}), 12)
        values = np.arange(4)[:, None] + np.array([10, 11, 13, 16])
        for effect, expected_change in zip(water_cost.effects(values).values(), (2, 4, 6, 2), strict=True):
            np.testing.assert_allclose(effect, expected_change)

    def test_cost_log_across_midnight(self):
        seq = water_cost.sequence("rt")
        info = {
            "start": {"seconds": 86399, "qpc": 100, "frequency": 1000},
            "end": {"seconds": 56, "qpc": 57100},
            "sequence": seq,
        }
        lines = [
            f"00:00:{i * 3:02}:000 Frame capture step {i + 1}/16: {step.split(':')[0]} (1 frames, settle 610)"
            for i, step in enumerate(seq.split(";"))
        ]
        lines.append("00:00:48:000 Capture done: 16 frames (16 steps)")
        self.assertEqual(water_cost.bounds("\n".join(lines), "rt", info)[0], ("rt0a", 1, 4))
        with self.assertRaises(ValueError):
            water_cost.bounds("\n".join(lines[1:]), "rt", info)
        with self.assertRaises(ValueError):
            water_cost.bounds("\n".join(lines[:-1]), "rt", info)

    def test_missing_water_work(self):
        log = "2 shown frames per rendered frame (counted).\n"
        for t in (15, 25):
            log += f"00:00:{t}:000 Ambient light ours (PathIndirect)\n"
            log += f"00:00:{t}:000 Water reflections: draws 540, passes 540, skipped 0.\n"
        args = ("pt", {"seconds": 0}, [("pt0a", 0, 35)])
        water_cost.validate_passes(log, *args)
        for bad in (
            log.replace("passes 540", "passes 539"),
            log.replace("PathIndirect", "RR"),
            log + "with Dynamic FG",
        ):
            with self.assertRaises(ValueError):
                water_cost.validate_passes(bad, *args)

    def test_interleaved_linear_drift(self):
        fade = np.array([0, 1, 1, 0, 1, 0, 0, 1])
        samples = 3 + np.arange(8) * 0.25 - 0.125 * fade
        np.testing.assert_allclose(shoreline.interleaved_changes(samples), [-0.125, 0, 0])
        with self.assertRaises(ValueError):
            shoreline.interleaved_changes(samples[:-1])
        samples[3] = np.nan
        with self.assertRaises(ValueError):
            shoreline.interleaved_changes(samples)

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
