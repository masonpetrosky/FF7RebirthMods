"""Offline tests for setup and the executable used for elevated captures."""

import hashlib
import io
import ssl
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import ANY, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from rebirthtex import setup_deps as deps


class TestPresentMon(unittest.TestCase):
    def setUp(self) -> None:
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        root = Path(directory.name)
        self.shared = root / "Shared Tools" / deps.PRESENTMON_VERSION / deps.PRESENTMON_ASSET
        self.local = root / "bin" / deps.PRESENTMON_ASSET
        self.shared.parent.mkdir(parents=True)
        self.local.parent.mkdir()
        self.data = b"test executable"
        self.enterContext(patch.multiple(
            deps, ROOT=root, SHARED_PRESENTMON=self.shared, LOCAL_PRESENTMON=self.local,
            DEPENDENCIES=[], PRESENTMON_SHA256=hashlib.sha256(self.data).hexdigest(),
        ))
        self.enterContext(redirect_stdout(io.StringIO()))

    def test_verified_shared_copy_wins_without_download(self) -> None:
        self.shared.write_bytes(self.data)
        self.local.write_bytes(b"stale")
        with patch("urllib.request.urlopen") as download:
            deps.main()
            download.assert_not_called()
        self.assertEqual(deps.require_presentmon(), self.shared)
        self.assertEqual(self.local.read_bytes(), b"stale")

    def test_standalone_setup_ignores_unversioned_exe_and_reuses_new_download(self) -> None:
        old = self.local.with_name("PresentMon.exe")
        old.write_bytes(b"previous release")
        with self.assertRaisesRegex(SystemExit, "rebirthtex setup"):
            deps.require_presentmon()
        with patch("urllib.request.urlopen", return_value=io.BytesIO(self.data)) as download:
            deps.main()
            deps.main()
            download.assert_called_once_with(deps.PRESENTMON_URL, timeout=120, context=ANY)
            context = download.call_args.kwargs["context"]
            self.assertEqual(context.verify_mode, ssl.CERT_REQUIRED)
            self.assertTrue(context.check_hostname)
            self.assertTrue(context.verify_flags & ssl.VERIFY_X509_STRICT)
            self.assertTrue(context.verify_flags & ssl.VERIFY_X509_PARTIAL_CHAIN)
        self.assertEqual(deps.require_presentmon(), self.local)
        self.assertEqual(old.read_bytes(), b"previous release")
        self.assertFalse(self.shared.exists())

    def test_damaged_files_block_setup_and_capture(self) -> None:
        for path in (self.local, self.shared):
            with self.subTest(path=path):
                path.write_bytes(b"bad executable")
                with self.assertRaisesRegex(SystemExit, "hash mismatch"):
                    deps.main()
                with self.assertRaisesRegex(SystemExit, "hash mismatch"):
                    deps.require_presentmon()
                self.assertEqual(path.read_bytes(), b"bad executable")
                path.write_bytes(self.data)

    def test_bad_download_is_never_installed(self) -> None:
        with patch("urllib.request.urlopen", return_value=io.BytesIO(b"bad download")), \
                self.assertRaisesRegex(SystemExit, "hash mismatch"):
            deps.main()
        self.assertFalse(self.local.exists())
        self.assertFalse(self.shared.exists())
