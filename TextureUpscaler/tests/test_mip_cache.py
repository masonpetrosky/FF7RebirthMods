"""Cache identity, integrity and interruption checks without a GPU or model runtime."""

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from rebirthtex import mip_cache


class MipCacheTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_identity(self):
        model = self.root / "same-name.pt"
        model.write_bytes(b"first")
        key = mip_cache.model_id(model)
        model.write_bytes(b"second")
        self.assertNotEqual(key, mip_cache.model_id(model))
        variants = {mip_cache.variant(key, srgb, fix, False) for srgb in (True, False) for fix in (True, False)}
        self.assertEqual(len(variants), 4)
        self.assertNotIn(mip_cache.variant(key, True, True, True), variants)

    def test_incomplete_entry(self):
        entry = self.root / "cache" / "mip.bin"
        self.assertIsNone(mip_cache.read_entry(entry, 4))
        mip_cache.write_entry(entry, b"good", 4)
        for size in (3, 5):
            with self.assertRaises(ValueError):
                mip_cache.read_entry(entry, size)
            with self.assertRaises(ValueError):
                mip_cache.write_entry(entry, b"good", size)
        self.assertEqual(mip_cache.read_entry(entry, 4), b"good")

    def test_interruption(self):
        entry = self.root / "mip.bin"
        entry.write_bytes(b"good")
        with patch.object(Path, "replace", side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            mip_cache.write_entry(entry, b"next", 4)
        self.assertEqual(list(self.root.iterdir()), [entry])
        self.assertEqual(entry.read_bytes(), b"good")
