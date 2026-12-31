"""Synthetic checks for the batch supervisor and independent pack verification."""

import importlib.util
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rebirthtex import iostore_writer as writer

from tools import batch_supervisor as supervisor

ROOT = Path(__file__).resolve().parents[1]


class BatchChecks(unittest.TestCase):
    def test_status(self):
        for code, output, expected in ((1, "", None), (0, "", None), (0, supervisor.GAME, True), (0, "idle", False)):
            with patch.object(subprocess, "run", return_value=subprocess.CompletedProcess([], code, output)):
                self.assertIs(supervisor.game_running(), expected)

    @unittest.skipUnless(importlib.util.find_spec("numpy"), "requires analysis environment")
    def test_empty_pack_fails(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "empty.utoc"
            writer.write_container(
                path, 1, [(writer.container_header_chunk_id(1), writer.build_container_header(1, {}), None)]
            )
            result = subprocess.run(
                [sys.executable, str(ROOT / "tools/verify_mod.py"), str(path.parent / "unused"), str(path)],
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Empty or inconsistent", result.stderr)

    @unittest.skipUnless(importlib.util.find_spec("numpy"), "requires analysis environment")
    def test_audit_scales(self):
        import numpy as np
        from tools.audit_mod import metrics

        old = np.full((16, 32, 4), 255, dtype=np.uint8)
        for scale in (2, 4):
            new = np.repeat(np.repeat(old, scale, axis=0), scale, axis=1)
            self.assertLess(metrics(old, new)["mad"], 0.001)
        with self.assertRaises(ValueError):
            metrics(old, old)
