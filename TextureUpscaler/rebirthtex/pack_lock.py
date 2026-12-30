"""Process lock shared by texture publication and both directions of the mod switch."""

import hashlib
import os
import tempfile
from contextlib import contextmanager
from pathlib import Path


def require_idle_switch(folder: Path, name: str) -> None:
    """Check under the destination lock. A dead switch still owns its split pack."""
    folder = folder.resolve()
    if folder.name.casefold() in ("~mods", "~mods_disabled"):
        receipt = folder.parent / "~mods_disabled" / f".{name}.switch.json"
        if os.path.lexists(receipt):
            raise RuntimeError(f"Finish the interrupted texture switch before publishing: {receipt}")


@contextmanager
def pack_lock(folder: Path, name: str):
    # One OS lock across both directions, including interrupted retries. Closing the
    # descriptor (also on process death) releases the lock. Windows removes the file.
    key = str((folder / name).resolve()).casefold()
    path = Path(tempfile.gettempdir()) / ("ff7-pack-" + hashlib.sha256(key.encode()).hexdigest() + ".lock")
    descriptor = os.open(path, os.O_CREAT | os.O_RDWR | getattr(os, "O_TEMPORARY", 0), 0o600)
    try:
        try:
            if os.name == "nt":
                import msvcrt

                msvcrt.locking(descriptor, msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            raise RuntimeError("another texture operation owns this pack") from error
        yield
    finally:
        os.close(descriptor)


def identity(file: Path):
    stat = file.stat(follow_symlinks=False)
    if file.is_symlink() or not file.is_file() or not stat.st_ino:
        raise ValueError(f"cannot identify pack file {file}")
    return [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns]
