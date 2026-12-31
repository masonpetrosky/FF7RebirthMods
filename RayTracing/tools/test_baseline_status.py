"""A text match cannot turn a failed GPU run into a pass."""

import hashlib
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
    def setUp(self):
        bash = shutil.which("bash")
        if os.name == "nt":
            git = shutil.which("git")
            bash = str(Path(git).parents[1] / "bin/bash.exe") if git else None
        if not bash or not Path(bash).is_file():
            self.skipTest("Git Bash or bash required")
        self.bash = bash
        self.runner = Path(__file__).with_name("run_tests.sh")

    def test_game_guard(self):
        guard = self.runner.with_name("no_game.sh")
        for query, override, expected in (
            ("return 1", "0", 3),
            ("return 0", "0", 3),
            ("echo ff7rebirth_.exe", "0", 3),
            ("echo idle", "0", 0),
            ("return 1", "1", 0),
        ):
            script = "tasklist() { " + query + '; }; ALLOW_GAME=$1; . "$2"'
            result = subprocess.run([self.bash, "-c", script, "guard", override, guard.as_posix()], capture_output=True)
            self.assertEqual(result.returncode, expected, (query, override, result.stderr))

    def test_active_cases(self):
        rows = [line.split() for line in baseline.INVENTORY.read_text().splitlines()]
        for args in ([], ["--synthetic"]):
            result = subprocess.run(
                [self.bash, self.runner.as_posix(), *args, "--list"], check=True, text=True, capture_output=True
            )
            expected = [row[0] for row in rows if not args or "synthetic" in row]
            self.assertEqual(result.stdout.splitlines(), expected)
        self.assertTrue(all(row[1] == "required" for row in rows))

    def test_runner_integrity(self):
        # Exercise the real queue and result accounting with two calls to one
        # shell fixture. No test executable, installed game or GPU is involved.
        script = self.runner.read_text()
        prefix = script[: script.index("r cut_generated ")]
        suffix = script[script.index('while [ -n "$active" ]') :]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tools = root / "tools"
            tools.mkdir()
            (root / "build").mkdir()
            (root / "build/CMakeCache.txt").write_text("DXC_EXE:FILEPATH=./dxc\n")
            (tools / "gpu_cases.txt").write_text("one required\ntwo required\n")
            (tools / "no_game.sh").write_text("true\n")
            for change, error in (
                ("between", "changed before execution"),
                ("inside", "changed during execution"),
                ("report", "Report changed after execution"),
            ):
                fixture = f"""
                fake_test() {{
                  echo passed
                  if [ "{change}" = inside ]; then echo replaced > fake_test; fi
                }}
                echo original > fake_test
                r one fake_test
                if [ "{change}" = between ]; then echo replaced > fake_test; fi
                if [ "{change}" = report ]; then echo altered > "$O/one.txt"; fi
                r two fake_test
                """
                (tools / "run_tests.sh").write_text(prefix + fixture + suffix, newline="\n")
                result = subprocess.run(
                    [self.bash, "tools/run_tests.sh", "-j1"], cwd=root, text=True, capture_output=True
                )
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(error, result.stdout + result.stderr)
                summary = root / "build/test_output/run.txt"
                if summary.exists():
                    self.assertNotIn("reports sha256", summary.read_text())
            lock = root / "build/gpu-suite.lock"
            lock.mkdir()
            summary.write_text("preserve")
            result = subprocess.run([self.bash, "tools/run_tests.sh"], cwd=root, text=True, capture_output=True)
            self.assertEqual(result.returncode, 2)
            self.assertIn("GPU suite locked", result.stderr)
            self.assertEqual(summary.read_text(), "preserve")

    def test_optional_sun_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "RayTracing"
            tools = root / "tools"
            tools.mkdir(parents=True)
            (root / "build").mkdir()
            (root / "build/CMakeCache.txt").write_text("DXC_EXE:FILEPATH=./dxc\n")
            (tools / "no_game.sh").write_bytes(b"true\n")
            shutil.copy(self.runner, tools)
            shutil.copy(baseline.INVENTORY, tools)
            exe = root / "build/sun_map_test.exe"
            exe.write_bytes(b'#!/bin/sh\necho "arguments=$#"\n')
            exe.chmod(0o755)

            def run():
                return subprocess.run(
                    [self.bash, "tools/run_tests.sh", "--only", "sun_map", "-j1"],
                    cwd=root,
                    text=True,
                    capture_output=True,
                )

            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("arguments=1", result.stdout)
            scenes = root.parent / "captures/sun-map"
            for name in ("street", "beach"):
                (scenes / name).mkdir(parents=True)
                self.assertEqual(run().returncode, 2)
                (scenes / name / "globals.bin").write_bytes(b"fixture")
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("arguments=3", result.stdout)


class BaselineStatus(unittest.TestCase):
    def test_repeat_requires_same_executables(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inventory = root / "cases"
            inventory.write_text("case required synthetic\n")
            dirs = [root / name for name in ("a", "b")]
            header = "mode gbv\nfailed 0\n"
            digest = hashlib.sha256(b"result").hexdigest()
            for folder in dirs:
                folder.mkdir()
                (folder / "executed.list").write_text("case\n")
                (folder / "case.txt").write_bytes(b"result")
                (folder / "run.txt").write_text(header + f"reports sha256\ncase.case {'a' * 64} {digest}\n")
            with patch.object(baseline, "INVENTORY", inventory):
                self.assertEqual(baseline.repeat_report(dirs), 0)
                marker = dirs[1] / "run.txt"
                marker.write_text(header + f"reports sha256\ncase.case {'b' * 64} {digest}\n")
                with self.assertRaisesRegex(ValueError, "executable changed.*case"):
                    baseline.repeat_report(dirs)
                marker.write_text(header)
                with self.assertRaisesRegex(ValueError, "legacy"):
                    baseline.repeat_report(dirs)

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
        self.record_run()
        self.executed = self.output / "executed.list"
        self.executed.write_text("case\n")

    def record_run(self):
        digest = hashlib.sha256((self.output / "case.txt").read_bytes()).hexdigest()
        (self.output / "run.txt").write_text(f"mode gbv\nfailed 0\nreports sha256\ncase.case {'a' * 64} {digest}\n")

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

    def test_empty_and_changed_reports(self):
        report = self.output / "case.txt"
        for data in (b"", b" \n\t"):
            report.write_bytes(data)
            self.record_run()
            self.assert_preserved()
        report.write_bytes(b"complete")
        marker = self.output / "run.txt"
        header = "mode gbv\nfailed 0\nreports sha256\n"
        marker.write_text(header)
        self.assert_preserved()
        marker.write_text("mode gbv\nfailed 0\n")
        self.assert_preserved()
        self.record_run()
        self.assertEqual(baseline.validate_inventory(self.output), {"case"})
        report.write_bytes(b"truncated")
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
