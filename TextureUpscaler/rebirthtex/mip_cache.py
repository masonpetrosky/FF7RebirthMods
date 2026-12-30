"""Versioned cache entries for encoded mips. Explicit fallback folders may use v1 filenames."""

import hashlib
import tempfile
from pathlib import Path


def model_id(path: Path) -> str:
    with path.open("rb") as model:
        return hashlib.file_digest(model, "sha256").hexdigest()[:24]


def variant(model: str, srgb: bool, color_fix: bool, normal: bool) -> str:
    settings = "normal" if normal else f"rgb-{int(srgb)}-cf{int(color_fix)}"
    return f"v2-{model}-{settings}"


def read_entry(path: Path, expected: int) -> bytes | None:
    try:
        data = path.read_bytes()
    except FileNotFoundError:
        return None
    if len(data) != expected:
        raise ValueError(f"Invalid cache entry {path}: expected {expected} bytes, found {len(data)}")
    return data


def write_entry(path: Path, data: bytes, expected: int) -> None:
    if len(data) != expected:
        raise ValueError(f"Invalid encoded mips for {path}: expected {expected} bytes, found {len(data)}")
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    try:
        with tmp:
            tmp.write(data)
        Path(tmp.name).replace(path)
    finally:
        Path(tmp.name).unlink(missing_ok=True)
