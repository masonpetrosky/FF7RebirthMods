"""Writes uncompressed UE 4.26 IoStore containers (.utoc/.ucas) in the layout FF7 Rebirth uses."""

from __future__ import annotations

import hashlib
import json
import os
import struct
import subprocess
import tempfile
from collections.abc import Iterable
from dataclasses import dataclass, field
from pathlib import Path

from .iostore import CONTAINER_HEADER, TOC_MAGIC, IoStoreReader, chunk_id
from .pack_lock import identity as file_identity
from .pack_lock import pack_lock, require_idle_switch

BLOCK_SIZE = 65536
FLAG_INDEXED = 8
TOC_VERSION_DIRECTORY_INDEX = 2
NAME_HASH_VERSION = 0xC1640000


@dataclass
class StoreEntry:
    """FPackageStoreEntry (32 bytes) plus the imported package ids it points to."""

    export_bundles_size: int
    export_count: int
    export_bundle_count: int
    load_order: int
    pad: int
    imported_packages: list[int] = field(default_factory=list)


def parse_container_header(data: bytes) -> tuple[int, dict[int, StoreEntry]]:
    """Parses FF7 Rebirth's container header (UE 4.26 with 4 extra bytes after PackageCount)."""
    container_id, _package_count, _extra = struct.unpack_from("<QIi", data, 0)
    pos = 16
    for _ in range(2):  # Names, NameHashes
        pos += 4 + struct.unpack_from("<i", data, pos)[0]
    count = struct.unpack_from("<i", data, pos)[0]
    pos += 4
    ids = struct.unpack_from(f"<{count}Q", data, pos)
    pos += 8 * count
    pos += 4  # store entries byte size
    entries = {}
    for i, package_id in enumerate(ids):
        base = pos + 32 * i
        size, exports, bundles, load_order, pad, n_imports, rel = struct.unpack_from("<QiiIIiI", data, base)
        imports = list(struct.unpack_from(f"<{n_imports}Q", data, base + 24 + rel)) if n_imports else []
        entries[package_id] = StoreEntry(size, exports, bundles, load_order, pad, imports)
    return container_id, entries


def build_container_header(container_id: int, entries: dict[int, StoreEntry]) -> bytes:
    ids = list(entries)
    out = bytearray(struct.pack("<QIi", container_id, len(ids), 0))
    out += struct.pack("<i", 0)  # Names
    out += struct.pack("<iQ", 8, NAME_HASH_VERSION)  # NameHashes (version only)
    out += struct.pack(f"<i{len(ids)}Q", len(ids), *ids)  # PackageIds
    table = bytearray()
    imports_blob = bytearray()
    imports_base = 32 * len(ids)
    for i, package_id in enumerate(ids):
        e = entries[package_id]
        field_pos = 32 * i + 24
        rel = imports_base + len(imports_blob) - field_pos if e.imported_packages else 0
        table += struct.pack(
            "<QiiIIiI",
            e.export_bundles_size,
            e.export_count,
            e.export_bundle_count,
            e.load_order,
            e.pad,
            len(e.imported_packages),
            rel,
        )
        imports_blob += struct.pack(f"<{len(e.imported_packages)}Q", *e.imported_packages)
    store = table + imports_blob
    out += struct.pack("<i", len(store)) + store
    out += struct.pack("<i", 0)  # CulturePackageMap
    out += struct.pack("<i", 0)  # PackageRedirects
    return bytes(out)


def _fstring(s: str) -> bytes:
    raw = s.encode("utf-8") + b"\0"
    return struct.pack("<i", len(raw)) + raw


def _directory_index(mount_point: str, files: list[tuple[str, int]]) -> bytes:
    """Builds FIoDirectoryIndexResource for (path relative to mount point, toc entry index) pairs."""
    none = 0xFFFFFFFF
    strings: list[str] = []
    string_index: dict[str, int] = {}

    def intern(s: str) -> int:
        if s not in string_index:
            string_index[s] = len(strings)
            strings.append(s)
        return string_index[s]

    dirs = [[none, none, none, none]]  # name, first child, next sibling, first file
    file_entries: list[list[int]] = []  # name, next file, user data
    children: dict[tuple[int, str], int] = {}
    for path, entry in files:
        parts = path.split("/")
        d = 0
        for part in parts[:-1]:
            key = (d, part)
            if key not in children:
                children[key] = len(dirs)
                dirs.append([intern(part), none, dirs[d][1], none])
                dirs[d][1] = children[key]
            d = children[key]
        file_entries.append([intern(parts[-1]), dirs[d][3], entry])
        dirs[d][3] = len(file_entries) - 1

    out = bytearray(_fstring(mount_point))
    out += struct.pack("<i", len(dirs)) + b"".join(struct.pack("<4I", *e) for e in dirs)
    out += struct.pack("<i", len(file_entries)) + b"".join(struct.pack("<3I", *e) for e in file_entries)
    out += struct.pack("<i", len(strings)) + b"".join(_fstring(s) for s in strings)
    return bytes(out)


def _identity(path: Path):
    try:
        return file_identity(path)
    except FileNotFoundError:
        return None


def _move_new(source: Path, target: Path) -> None:
    """Move on the same volume without overwriting an unexpected arrival."""
    if os.name == "nt":
        source.rename(target)
    else:
        os.link(source, target)
        source.unlink()


def _rollback_dir(toc: Path) -> Path:
    return toc.parent / f".{toc.stem}.rollback"


@dataclass(frozen=True)
class _PackMember:
    target: Path
    saved: Path
    withdrawn: Path
    original: list[int] | None
    new: list[int]

    def check_ownership(self, complete: bool) -> None:
        live, saved, held = _identity(self.target), _identity(self.saved), _identity(self.withdrawn)
        if (
            live not in (None, self.original, self.new)
            or saved not in (None, self.original)
            or held not in (None, self.new)
        ):
            raise RuntimeError(f"Competing pack file preserved. Inspect {self.saved.parent}")
        if not complete and self.original is not None and self.original not in (saved, live):
            raise RuntimeError(f"Missing original pack file. Inspect {self.saved.parent}")

    def clean_up(self) -> None:
        for path, expected in ((self.saved, self.original), (self.withdrawn, self.new)):
            if os.path.lexists(path):
                if _identity(path) != expected:
                    raise RuntimeError(f"Recovery file changed. Inspect {path}")
                path.unlink()


def _read_receipt(toc: Path, receipt: Path) -> list[_PackMember]:
    backup = receipt.parent
    file_identity(receipt)
    records = json.loads(receipt.read_text(encoding="utf-8"))
    if not isinstance(records, dict) or set(records) not in ({".ucas", ".utoc"}, {".ucas", ".pak", ".utoc"}):
        raise ValueError(f"Invalid pack receipt: {receipt}")

    def valid(value):
        return isinstance(value, list) and len(value) == 4 and all(type(n) is int for n in value) and value[1] > 0

    # Derive every path locally. A receipt may only describe this pack's fixed suffixes.
    members = []
    known = {receipt}
    for ext in (".ucas", ".pak", ".utoc"):
        if ext not in records:
            continue
        pair = records[ext]
        if (
            not isinstance(pair, list)
            or len(pair) != 2
            or pair[0] == pair[1]
            or not valid(pair[1])
            or not (pair[0] is None or valid(pair[0]))
        ):
            raise ValueError(f"Invalid pack identities: {receipt}")
        target = toc.with_suffix(ext)
        member = _PackMember(target, backup / target.name, backup / ("withdrawn-" + target.name), pair[0], pair[1])
        members.append(member)
        known.update((member.saved, member.withdrawn))
    if set(backup.iterdir()) - known:
        raise RuntimeError(f"Unrecognized recovery files. Inspect {backup}")
    return members


def _restore(members: list[_PackMember]) -> None:
    # Withdraw in reverse publication order, then put the old data back before its TOC.
    for member in reversed(members):
        if _identity(member.target) == member.new:
            _move_new(member.target, member.withdrawn)
            if _identity(member.withdrawn) != member.new:
                _move_new(member.withdrawn, member.target)
                raise RuntimeError(f"Competing pack file preserved. Inspect {member.target}")
    for member in members:
        if member.original is not None and _identity(member.target) != member.original:
            if _identity(member.saved) != member.original:
                raise RuntimeError(f"Original changed. Inspect {member.saved}")
            _move_new(member.saved, member.target)


def _recover(toc: Path) -> None:
    """Under the pack lock, finish a complete install or restore the original set, TOC last."""
    backup = _rollback_dir(toc)
    if not os.path.lexists(backup):
        return
    if backup.is_symlink() or backup.resolve() != backup.parent.resolve() / backup.name:
        raise ValueError(f"Invalid rollback directory: {backup}")
    receipt = backup / "publication.json"
    if not os.path.lexists(receipt):
        if not any(backup.iterdir()):  # Interrupted before the first move or after journal removal.
            backup.rmdir()
            return
        raise FileExistsError(f"Unrecognized rollback files: {backup}")
    members = _read_receipt(toc, receipt)
    complete = all(_identity(m.target) == m.new for m in members)
    for member in members:
        member.check_ownership(complete)
    if not complete:
        _restore(members)
    for member in members:
        if _identity(member.target) != (member.new if complete else member.original):
            raise RuntimeError(f"Pack changed during recovery. Inspect {backup}")
    for member in members:
        member.clean_up()
    receipt.unlink()
    backup.rmdir()


def _publish(staged: list[Path], destination: Path, expected: dict) -> None:
    """Publish the TOC last. Flush the rollback receipt before moving any live file."""
    toc = destination / staged[-1].name
    backup = _rollback_dir(toc)
    if any(_identity(path) != identity for path, identity in expected.items()):
        raise RuntimeError(f"Pack changed during staging: {toc}")
    records = {source.suffix: [expected[destination / source.name], file_identity(source)] for source in staged}
    pending = staged[-1].parent / "publication.json"
    with pending.open("x", encoding="utf-8") as file:
        json.dump(records, file)
        file.flush()
        os.fsync(file.fileno())
    backup.mkdir()
    try:
        pending.rename(backup / pending.name)
        for target in reversed(expected):
            if expected[target] is not None:
                old = backup / target.name
                _move_new(target, old)
                if _identity(old) != expected[target]:
                    raise RuntimeError(f"Pack changed during backup: {target}")
        for source in staged:
            _move_new(source, destination / source.name)
        if any(_identity(destination / source.name) != records[source.suffix][1] for source in staged):
            raise RuntimeError("Published pack changed during installation")
    except FileExistsError:
        # A no-replace move encountered another owner. Leave both sets for inspection.
        raise
    except BaseException:
        _recover(toc)
        raise
    _recover(toc)


def write_container(
    utoc_path: Path,
    container_id: int,
    chunks: Iterable[tuple[bytes, bytes, str | None]],
    mount_point: str = "../../../",
    *,
    repak: Path | None = None,
) -> None:
    """Stage the full set beside the destination so each rename stays on one volume."""
    target = Path(utoc_path)
    target.parent.mkdir(parents=True, exist_ok=True)
    suffixes = (".ucas", ".pak", ".utoc") if repak is not None else (".ucas", ".utoc")
    with pack_lock(target.parent, target.stem):
        require_idle_switch(target.parent, target.stem)
        _recover(target)
        originals = {target.with_suffix(ext): _identity(target.with_suffix(ext)) for ext in suffixes}
    with tempfile.TemporaryDirectory(dir=target.parent, prefix=".iostore-") as tmp:
        toc = Path(tmp) / target.name
        _stream_container(toc, container_id, chunks, mount_point)
        reader = IoStoreReader(toc)
        data = toc.with_suffix(".ucas")
        expected = sum((size + 15) // 16 * 16 for _, size, _, _ in reader.blocks)
        if reader.header.container_id != container_id or data.stat().st_size != expected:
            raise ValueError("Incomplete staged IoStore container")
        files = [data]
        if repak is not None:
            pak = toc.with_suffix(".pak")
            empty = Path(tmp) / "empty"
            empty.mkdir()
            subprocess.run(
                [str(repak), "pack", "--version", "V11", "--mount-point", "/", str(empty), str(pak)],
                check=True,
                capture_output=True,
            )
            if not pak.stat().st_size:
                raise ValueError("Empty staged pak")
            files.append(pak)
        with pack_lock(target.parent, target.stem):
            require_idle_switch(target.parent, target.stem)
            _publish([*files, toc], target.parent, originals)


def _stream_container(
    utoc_path: Path, container_id: int, chunks: Iterable[tuple[bytes, bytes, str | None]], mount_point: str
) -> None:
    """chunks: iterable of (chunk id, data, path relative to the mount point or None).

    Chunk data is streamed straight to the .ucas, so arbitrarily large containers can be written."""
    utoc_path = Path(utoc_path)
    utoc_path.parent.mkdir(parents=True, exist_ok=True)
    ids: list[bytes] = []
    seen_ids: set[bytes] = set()
    paths: list[str | None] = []
    blocks: list[tuple[int, int, int]] = []
    offsets: list[tuple[int, int]] = []
    metas = bytearray()
    virtual = 0
    written = 0
    with open(utoc_path.with_suffix(".ucas"), "wb") as ucas:
        for cid, data, path in chunks:
            if len(cid) != 12 or cid in seen_ids:
                raise ValueError(f"Invalid or duplicate chunk ID: {cid.hex()}")
            seen_ids.add(cid)
            ids.append(cid)
            paths.append(path)
            offsets.append((virtual, len(data)))
            for start in range(0, len(data), BLOCK_SIZE):
                piece = data[start : start + BLOCK_SIZE]
                blocks.append((written, len(piece), len(piece)))
                padding = -len(piece) % 16
                ucas.write(piece + b"\0" * padding)
                written += len(piece) + padding
            virtual += -(-len(data) // BLOCK_SIZE) * BLOCK_SIZE
            metas += hashlib.sha1(data).digest() + b"\0" * 12 + b"\0"

    files = [(path, i) for i, path in enumerate(paths) if path]
    directory = _directory_index(mount_point, files) if files else b""

    header = bytearray(144)
    header[0:16] = TOC_MAGIC
    struct.pack_into(
        "<B3xIIIIIIIIIQ",
        header,
        16,
        TOC_VERSION_DIRECTORY_INDEX,
        144,
        len(ids),
        len(blocks),
        12,
        0,
        32,
        BLOCK_SIZE,
        len(directory),
        0,
        container_id,
    )
    header[80] = FLAG_INDEXED if files else 0

    toc = bytearray(header)
    for cid in ids:
        toc += cid
    for offset, length in offsets:
        toc += offset.to_bytes(5, "big") + length.to_bytes(5, "big")
    for offset, comp, raw in blocks:
        toc += offset.to_bytes(5, "little") + comp.to_bytes(3, "little") + raw.to_bytes(3, "little") + b"\0"
    toc += directory
    toc += metas
    utoc_path.write_bytes(toc)


def container_header_chunk_id(container_id: int) -> bytes:
    return chunk_id(container_id, CONTAINER_HEADER)
