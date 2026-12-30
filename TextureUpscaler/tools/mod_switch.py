r"""Turns the texture mod on or off for A/B testing (the game must be closed).

Usage: mod_switch.py on|off|status [mod name]
"Off" moves the mod's files to Paks\\~mods_disabled, "on" moves them back."""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import tempfile
from contextlib import contextmanager
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from rebirthtex.pack_name import validate_pack_name

PAKS = Path(r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Content\Paks")
ENABLED = PAKS / "~mods"
DISABLED = PAKS / "~mods_disabled"


def pack(folder, name):
    return [folder / (name + suffix) for suffix in (".ucas", ".pak", ".utoc")]


def identity(file):
    stat = file.stat(follow_symlinks=False)
    if file.is_symlink() or not file.is_file() or not stat.st_ino:
        raise ValueError(f"cannot identify pack file {file}")
    return [stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns]


def begin_switch(journal, files):
    # Publish the complete receipt before any move. A partial write has no authority.
    pending = tempfile.NamedTemporaryFile(dir=journal.parent, mode="w", delete=False)
    try:
        with pending:
            json.dump({file.suffix: identity(file) for file in files}, pending)
            pending.flush()
            os.fsync(pending.fileno())
        os.link(pending.name, journal)
    finally:
        os.unlink(pending.name)


@contextmanager
def pack_lock(name):
    # One OS lock across both directions, including interrupted retries. Closing the
    # descriptor (also on process death) releases the lock. Windows removes the file.
    key = str((ENABLED / name).resolve()).casefold()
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
            raise RuntimeError("another texture switch owns this pack") from error
        yield
    finally:
        os.close(descriptor)


def switch(action, name):
    validate_pack_name(name)
    if action not in ("on", "off", "status"):
        raise ValueError("expected on, off or status")
    if action == "status":
        return
    with pack_lock(name):
        switch_locked(action, name)


def switch_locked(action, name):
    running = subprocess.run(["tasklist", "/FI", "IMAGENAME eq ff7rebirth_.exe", "/NH"], capture_output=True, text=True)
    if running.returncode or not running.stdout.strip():
        raise RuntimeError("could not verify game status")
    if "ff7rebirth_.exe" in running.stdout.lower():
        raise RuntimeError("close the game first")

    src, dst = (DISABLED, ENABLED) if action == "on" else (ENABLED, DISABLED)
    files, targets = pack(src, name), pack(dst, name)
    journal = DISABLED / f".{name}.switch.json"
    if not journal.exists():
        if all(p.is_file() for p in targets) and not any(os.path.lexists(p) for p in files):
            return
        if any(os.path.lexists(p) for p in targets):
            raise FileExistsError(f"conflicting pack in {dst}")
        if not all(p.is_file() and not p.is_symlink() for p in files):
            raise FileNotFoundError(f"missing or incomplete pack in {src}")
        dst.mkdir(exist_ok=True)
        begin_switch(journal, files)

    # A retry in either direction is safe only if each original still exists exactly once.
    receipt = json.loads(journal.read_text())
    if not isinstance(receipt, dict) or set(receipt) != {file.suffix for file in files}:
        raise ValueError("invalid texture switch receipt")
    moves = []
    for source, target in zip(files, targets):
        present = [p for p in (source, target) if os.path.lexists(p)]
        if len(present) != 1 or identity(present[0]) != receipt[source.suffix]:
            raise RuntimeError(f"pack changed during switch, inspect {journal}")
        if present[0] == source:
            moves.append((source, target))
    if action == "off":
        moves.reverse()  # Hide the TOC first. Enable it last, including during rollback.
    moved = []
    try:
        for source, target in moves:
            source.rename(target)  # Windows refuses a competing destination.
            moved.append((source, target))
        if any(identity(p) != receipt[p.suffix] for p in targets):
            raise RuntimeError("pack changed during switch")
    except BaseException:
        for source, target in reversed(moved):
            if identity(target) != receipt[target.suffix]:
                raise RuntimeError(f"rollback stopped at changed file {target}") from None
            target.rename(source)
        if all(p.is_file() and identity(p) == receipt[p.suffix] for p in files):
            journal.unlink()
        raise
    journal.unlink()


def main(action: str, mod_name: str = "FF7RebirthTextureUpscaler_P") -> None:
    try:
        switch(action, mod_name)
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(f"Switch failed. Check both pack folders before launching: {error}") from error
    if (DISABLED / f".{mod_name}.switch.json").exists():
        print("Interrupted switch. Keep the game closed and retry on or off to finish.")
    for label, folder in (("enabled", ENABLED), ("disabled", DISABLED)):
        print(f"{label}: {sorted(p.name for p in pack(folder, mod_name) if p.is_file()) or 'none'}")


if __name__ == "__main__":
    main(*sys.argv[1:])
