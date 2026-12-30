"""A text match cannot turn a failed GPU run into a pass."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import test_baseline as baseline


class RunnerInventory(unittest.TestCase):
    def test_active_cases(self):
        bash = shutil.which("bash")
        if os.name == "nt":
            git = shutil.which("git")
            bash = str(Path(git).parents[1] / "bin/bash.exe") if git else None
        if not bash or not Path(bash).is_file():
            self.skipTest("Git Bash or bash required")
        runner = Path(__file__).with_name("run_tests.sh")
        rows = [line.split() for line in baseline.INVENTORY.read_text().splitlines()]
        for args in ([], ["--synthetic"]):
            result = subprocess.run(
                [bash, runner.as_posix(), *args, "--list"], check=True, text=True, capture_output=True
            )
            expected = [row[0] for row in rows if not args or "synthetic" in row]
            self.assertEqual(result.stdout.splitlines(), expected)
        self.assertTrue(all(row[1] == "required" for row in rows))


class BaselineStatus(unittest.TestCase):
    def test_measurement_fields(self):
        self.assertEqual(
            baseline.MEASUREMENT.findall("frame 2 ratio -0.5 radiance 4e+08 3.99e+08"), ["-0.5", "4e+08", "3.99e+08"]
        )

    def test_repeat_report(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inventory = root / "cases"
            inventory.write_text("case required synthetic\n")
            dirs = [root / name for name in ("a", "b", "c")]
            for folder in dirs:
                folder.mkdir()
                (folder / "executed.list").write_text("case\n")
                (folder / "run.txt").write_text("mode gbv\nfailed 0\n")
                (folder / "case.txt").write_text("eye 0.80\nerrors 0\n")
            with patch.object(baseline, "INVENTORY", inventory):
                self.assertEqual(baseline.repeat_report(dirs), 0)
                (dirs[1] / "case.txt").write_text("eye 1.16\nerrors 0\n")
                with patch("builtins.print") as report:
                    self.assertEqual(baseline.repeat_report(dirs), 1)
                    report.assert_any_call("case:1 decimal 1: 0.80..1.16 (spread 0.36)")
                (dirs[1] / "case.txt").write_text("eye 0.80\nerrors 1\n")
                self.assertEqual(baseline.repeat_report(dirs), 1)
                with self.assertRaises(ValueError):
                    baseline.repeat_report([dirs[0], dirs[0]])
                for marker in ("mode plain\nfailed 0\n", "mode gbv\nfailed 1\n"):
                    (dirs[1] / "run.txt").write_text(marker)
                    with self.assertRaises(ValueError):
                        baseline.repeat_report(dirs)
                (dirs[1] / "run.txt").write_text("mode gbv\nfailed 0\n")
                (dirs[1] / "executed.list").write_text("case\nextra\n")
                (dirs[1] / "extra.txt").write_text("more\n")
                with self.assertRaises(ValueError):
                    baseline.repeat_report(dirs)

    def test_identical_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "output"
            saved = Path(tmp) / "saved"
            inventory = Path(tmp) / "cases"
            inventory.write_text("case required synthetic\n")
            for folder in (output, saved / "gbv"):
                folder.mkdir(parents=True)
                (folder / "executed.list").write_text("case\n")
                (folder / "case.txt").write_text("same text")
                (folder / "run.txt").write_text("mode gbv\nfailed 0\n")
            with (
                patch.object(baseline, "OUTPUT", output),
                patch.object(baseline, "INVENTORY", inventory),
                patch.object(baseline, "BASELINES", saved),
                patch.object(sys, "argv", ["test_baseline.py", "diff"]),
            ):
                self.assertEqual(baseline.main(), 0)
                for marker in ("mode plain\nfailed 0\n", "mode gbv\nfailed 1\n"):
                    (saved / "gbv/run.txt").write_text(marker)
                    self.assertEqual(baseline.main(), 1)
                (saved / "gbv/run.txt").write_text("mode gbv\nfailed 0\n")
                for folder in (output, saved / "gbv"):
                    (folder / "executed.list").write_text("")
                    self.assertEqual(baseline.main(), 1)
                    (folder / "executed.list").write_text("case\n")
                (output / "run.txt").write_text("mode gbv\nfailed 1\n")
                self.assertEqual(baseline.main(), 1)


class BaselineReplacement(unittest.TestCase):
    def setUp(self):
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.output = root / "output"
        self.saved = root / "saved" / "gbv"
        self.saved.mkdir(parents=True)
        self.output.mkdir()
        inventory = root / "cases"
        inventory.write_text("case required synthetic\n")
        self.enterContext(
            patch.multiple(baseline, OUTPUT=self.output, BASELINES=self.saved.parent, INVENTORY=inventory)
        )
        self.enterContext(patch.object(sys, "argv", ["test_baseline.py", "save"]))
        (self.saved / "case.txt").write_text("old")
        (self.output / "case.txt").write_text("new")
        (self.output / "run.txt").write_text("mode gbv\nfailed 0\nskipped 1\n")
        self.executed = self.output / "executed.list"
        self.executed.write_text("case\n")

    def assert_preserved(self):
        self.assertNotEqual(baseline.main(), 0)
        self.assertEqual((self.saved / "case.txt").read_text(), "old")
        self.assertEqual(list(self.saved.parent.iterdir()), [self.saved])

    def test_coverage(self):
        self.assertEqual(baseline.coverage(baseline.validate_inventory(self.output)), "Required GPU cases run: 1")

    def test_incomplete(self):
        self.executed.unlink()
        self.assert_preserved()
        for names in ("", "case\ncase", "case\nextra", "case\nunknown"):
            self.executed.write_text(names)
            self.assert_preserved()
        self.executed.write_text("case")
        (self.output / "extra.txt").write_text("extra")
        self.assert_preserved()
        self.executed.write_text("extra")
        (self.output / "case.txt").unlink()
        self.assert_preserved()

    def test_run_marker(self):
        for fields in ("mode gbv\nfailed 1", "mode gbv\nfailed -1", "mode ..\nfailed 0", "mode gbv\nfailed x"):
            (self.output / "run.txt").write_text(fields)
            self.assert_preserved()

    def test_copy_failure(self):
        with patch.object(baseline.shutil, "copyfile", side_effect=OSError("copy failed")):
            self.assert_preserved()

    def test_swap_failure(self):
        rename = Path.rename

        def fail_install(path, dest):
            if path.name == "new":
                raise OSError("swap failed")
            return rename(path, dest)

        with patch.object(Path, "rename", new=fail_install):
            self.assert_preserved()

    def test_success(self):
        self.assertEqual(baseline.main(), 0)
        self.assertEqual((self.saved / "case.txt").read_text(), "new")
        self.assertEqual((self.saved / "executed.list").read_bytes(), self.executed.read_bytes())
        self.assertEqual(list(self.saved.parent.iterdir()), [self.saved])


if __name__ == "__main__":
    unittest.main()
