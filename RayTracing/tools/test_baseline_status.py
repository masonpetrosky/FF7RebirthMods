"""A text match cannot turn a failed GPU run into a pass."""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import test_baseline as baseline


class BaselineStatus(unittest.TestCase):
    def test_identical_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "output"
            saved = Path(tmp) / "saved"
            for folder in (output, saved / "gbv"):
                folder.mkdir(parents=True)
                (folder / "case.txt").write_text("same text")
                (folder / "run.txt").write_text("mode gbv\nfailed 0\n")
            with (
                patch.object(baseline, "OUTPUT", output),
                patch.object(baseline, "BASELINES", saved),
                patch.object(sys, "argv", ["test_baseline.py", "diff"]),
            ):
                self.assertEqual(baseline.main(), 0)
                (output / "run.txt").write_text("mode gbv\nfailed 1\n")
                self.assertEqual(baseline.main(), 1)


if __name__ == "__main__":
    unittest.main()
