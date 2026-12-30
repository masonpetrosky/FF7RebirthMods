r"""Turns the texture mod on or off for A/B testing (the game must be closed).

Usage: mod_switch.py on|off|status [mod name]
"Off" moves the mod's files to Paks\\~mods_disabled, "on" moves them back."""

from __future__ import annotations

import os
import re
import subprocess
import sys
from pathlib import Path

PAKS = Path(r"C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Content\Paks")
ENABLED = PAKS / "~mods"
DISABLED = PAKS / "~mods_disabled"


def pack(folder, name):
    return [folder / (name + suffix) for suffix in (".ucas", ".pak", ".utoc")]


def switch(action, name):
    if action not in ("on", "off", "status") or not re.fullmatch(r"[\w-][\w .-]*[\w-]|[\w-]", name):
        raise ValueError("expected on, off or status and a literal pack name")
    if action == "status":
        return
    running = subprocess.run(["tasklist", "/FI", "IMAGENAME eq ff7rebirth_.exe", "/NH"], capture_output=True, text=True)
    if running.returncode or not running.stdout.strip():
        raise RuntimeError("could not verify game status")
    if "ff7rebirth_.exe" in running.stdout.lower():
        raise RuntimeError("close the game first")

    src, dst = (DISABLED, ENABLED) if action == "on" else (ENABLED, DISABLED)
    files, targets = pack(src, name), pack(dst, name)
    if all(p.is_file() for p in targets) and not any(os.path.lexists(p) for p in files):
        return
    if any(os.path.lexists(p) for p in targets):
        raise FileExistsError(f"conflicting pack in {dst}")
    if not all(p.is_file() and not p.is_symlink() for p in files):
        raise FileNotFoundError(f"missing or incomplete pack in {src}")

    dst.mkdir(exist_ok=True)
    moves = list(zip(files, targets))
    if action == "off":
        moves.reverse()  # Hide the TOC first. Enable it last, including during rollback.
    moved = []
    try:
        for source, target in moves:
            source.rename(target)  # Windows refuses a competing destination, with no copy fallback.
            moved.append((source, target))
    except BaseException:
        for source, target in reversed(moved):
            target.rename(source)
        raise


def main(action: str, mod_name: str = "FF7RebirthTextureUpscaler_P") -> None:
    try:
        switch(action, mod_name)
    except (OSError, ValueError, RuntimeError) as error:
        raise SystemExit(f"Switch failed. Check both pack folders before launching: {error}") from error
    for label, folder in (("enabled", ENABLED), ("disabled", DISABLED)):
        print(f"{label}: {sorted(p.name for p in pack(folder, mod_name) if p.is_file()) or 'none'}")


if __name__ == "__main__":
    main(*sys.argv[1:])
