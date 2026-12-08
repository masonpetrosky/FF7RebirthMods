"""Unit and randomized round-trip tests for TextureUpscaler binary formats.

Zero external dependencies (stdlib unittest + random) so they run locally and in CI without game paks.
Run with:
  python -m unittest discover -s TextureUpscaler/tests -v
"""

from __future__ import annotations

import random
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from rebirthtex import cityhash, dds, iostore, iostore_writer


class TestCityHash64(unittest.TestCase):
    def test_empty_and_known_constants(self) -> None:
        self.assertEqual(cityhash.cityhash64(b""), cityhash.K2)

    def test_all_length_branches_and_determinism(self) -> None:
        # Exercise every size regime: 0, 1..3, 4..7, 8..16, 17..32, 33..64, 65..128, >128.
        rng = random.Random(20261208)
        lengths = [0, 1, 2, 3, 4, 5, 7, 8, 12, 16, 17, 24, 32, 33, 48, 64, 65, 96, 128, 129, 257, 512]
        seen: set[int] = set()
        for n in lengths:
            payload = rng.randbytes(n)
            h1 = cityhash.cityhash64(payload)
            h2 = cityhash.cityhash64(payload)
            self.assertEqual(h1, h2)
            self.assertGreaterEqual(h1, 0)
            self.assertLess(h1, 1 << 64)
            seen.add(h1)
            if n > 0:
                flipped = bytearray(payload)
                flipped[n // 2] ^= 0x01
                self.assertNotEqual(h1, cityhash.cityhash64(bytes(flipped)))
        self.assertEqual(len(seen), len(lengths))


class TestDdsRoundTrip(unittest.TestCase):
    def _mip_bytes(self, w: int, h: int, dxgi: int, rng: random.Random) -> bytes:
        block, size = dds._block_info(dxgi)
        n = ((w + block - 1) // block) * ((h + block - 1) // block) * size
        return rng.randbytes(n)

    def test_roundtrip_all_formats_and_mip_chains(self) -> None:
        rng = random.Random(20261208)
        dims = [(1, 1, 1), (4, 4, 3), (7, 5, 3), (32, 16, 5), (64, 64, 7)]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for pf in dds.DXGI:
                for srgb in (False, True):
                    fmt = dds.dxgi_format(pf, srgb)
                    for w0, h0, mip_count in dims:
                        mips: list[bytes] = []
                        w, h = w0, h0
                        for _ in range(mip_count):
                            mips.append(self._mip_bytes(w, h, fmt, rng))
                            w, h = max(1, w // 2), max(1, h // 2)
                        out = tmp / f"{pf}_{fmt}_{w0}x{h0}.dds"
                        dds.write(out, w0, h0, fmt, mips)
                        rw, rh, rfmt, rmips = dds.read(out)
                        self.assertEqual((rw, rh, rfmt), (w0, h0, fmt))
                        self.assertEqual(rmips, mips)

    def test_malformed_dds_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            bad_magic = tmp / "bad_magic.dds"
            bad_magic.write_bytes(b"NOPE" + b"\0" * 160)
            with self.assertRaises(ValueError):
                dds.read(bad_magic)

            bad_fourcc = tmp / "bad_fourcc.dds"
            raw = bytearray(160)
            raw[0:4] = b"DDS "
            raw[84:88] = b"DXT1"
            bad_fourcc.write_bytes(bytes(raw))
            with self.assertRaises(ValueError):
                dds.read(bad_fourcc)

            bad_dxgi = tmp / "bad_dxgi.dds"
            raw[84:88] = b"DX10"
            struct.pack_into("<I", raw, 128, 9999)
            bad_dxgi.write_bytes(bytes(raw))
            with self.assertRaises(ValueError):
                dds.read(bad_dxgi)


class TestIoStoreRoundTrip(unittest.TestCase):
    def test_container_header_property_roundtrip(self) -> None:
        rng = random.Random(20261208)
        for pkg_count in (0, 1, 5, 25):
            container_id = rng.getrandbits(64)
            entries: dict[int, iostore_writer.StoreEntry] = {}
            for i in range(pkg_count):
                pid = (rng.getrandbits(64) | 1) + i
                n_imports = rng.choice([0, 0, 1, 3, 7])
                entries[pid] = iostore_writer.StoreEntry(
                    export_bundles_size=rng.randint(0, 1 << 24),
                    export_count=rng.randint(0, 100),
                    export_bundle_count=rng.randint(0, 10),
                    load_order=rng.randint(0, 50),
                    pad=0,
                    imported_packages=[rng.getrandbits(64) for _ in range(n_imports)],
                )
            blob = iostore_writer.build_container_header(container_id, entries)
            parsed_id, parsed_entries = iostore_writer.parse_container_header(blob)
            self.assertEqual(parsed_id, container_id)
            self.assertEqual(parsed_entries, entries)

    def test_write_and_read_container_multiblock_and_directories(self) -> None:
        rng = random.Random(20261208)
        container_id = 0x1122334455667788
        header_cid = iostore_writer.container_header_chunk_id(container_id)
        pkg_a = 0xAABBCCDDEEFF0001
        pkg_b = 0xAABBCCDDEEFF0002
        pkg_c = 0xAABBCCDDEEFF0003
        header_blob = iostore_writer.build_container_header(
            container_id,
            {
                pkg_a: iostore_writer.StoreEntry(123, 1, 1, 0, 0, [pkg_b]),
                pkg_b: iostore_writer.StoreEntry(456, 2, 1, 0, 0, []),
            },
        )
        chunks: list[tuple[bytes, bytes, str | None]] = [
            (header_cid, header_blob, None),
            (iostore.chunk_id(pkg_a, iostore.EXPORT_BUNDLE_DATA), rng.randbytes(173), "End/Content/A/TexA.uasset"),
            (iostore.chunk_id(pkg_a, iostore.BULK_DATA), rng.randbytes(iostore_writer.BLOCK_SIZE * 2 + 12345), "End/Content/A/TexA.ubulk"),
            (iostore.chunk_id(pkg_b, iostore.EXPORT_BUNDLE_DATA), b"", "End/Content/B/Empty.uasset"),
            (iostore.chunk_id(pkg_c, iostore.EXPORT_BUNDLE_DATA), rng.randbytes(iostore_writer.BLOCK_SIZE), "RootAsset.uasset"),
            (iostore.chunk_id(pkg_c, iostore.BULK_DATA), rng.randbytes(17), None),
        ]

        with tempfile.TemporaryDirectory() as td:
            utoc = Path(td) / "test_P.utoc"
            iostore_writer.write_container(utoc, container_id, chunks, mount_point="../../../")
            reader = iostore.IoStoreReader(utoc)
            self.assertEqual(reader.header.container_id, container_id)
            self.assertEqual(reader.header.entry_count, len(chunks))
            for idx, (cid, expected, rel_path) in enumerate(chunks):
                self.assertIn(cid, reader)
                self.assertEqual(reader.read(cid), expected)
                if rel_path is not None:
                    self.assertEqual(reader.paths[idx], "../../../" + rel_path)
                else:
                    self.assertNotIn(idx, reader.paths)
            self.assertEqual(iostore.chunk_type(header_cid), iostore.CONTAINER_HEADER)
            self.assertEqual(iostore.chunk_package_id(chunks[1][0]), pkg_a)

    def test_malformed_toc_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            bad = tmp / "bad.utoc"
            bad.write_bytes(b"NOT_A_TOC" + b"\0" * 160)
            with self.assertRaises(ValueError):
                iostore.IoStoreReader(bad)

            enc = tmp / "enc.utoc"
            header = bytearray(144)
            header[0:16] = iostore.TOC_MAGIC
            header[80] = iostore.FLAG_ENCRYPTED
            enc.write_bytes(bytes(header))
            with self.assertRaises(ValueError):
                iostore.IoStoreReader(enc)


if __name__ == "__main__":
    unittest.main()
