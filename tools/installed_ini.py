"""The installed combined add-on's ini (FF7RebirthMods.ini beside the game), a key at a time, for the session scripts
that set up what the add-on re-reads while the game runs (the ray tracing's CaptureSequence at each capture key).
installed_ini.py SECTION KEY            prints the value
installed_ini.py SECTION KEY VALUE      sets it (the key is added at the section's end if it has none)
SECTION without brackets, e.g. FF7RebirthRayTracing. Every other line and each line's own ending is kept.
"""

import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from perf_session import GAME_DIR
from session_files import write_bytes

INI = os.path.join(GAME_DIR, "FF7RebirthMods.ini")
RAY_TRACING = "FF7RebirthRayTracing"


def _lines(path):
    with open(path, encoding="utf-8", errors="surrogateescape", newline="") as source:
        text = source.read()
    return re.findall(r"[^\n]*\n|[^\n]+$", text), "\r\n" if "\r\n" in text else "\n"


def _section(lines, section):
    """The section's first line's index and the one after its last."""
    start = next(i for i, line in enumerate(lines) if line.strip() == f"[{section}]")
    end = next((i for i in range(start + 1, len(lines)) if lines[i].startswith("[")), len(lines))
    return start, end


def value(section, name):
    lines, _ = _lines(INI)
    start, end = _section(lines, section)
    for line in lines[start + 1 : end]:
        if line.startswith(name + "="):
            return line[len(name) + 1 :].strip()
    return ""


def set_key(path, section, name, new, *, create_section=False):
    """Preserve untouched bytes. A/B edits keep an unterminated last key."""
    lines, newline = _lines(path)
    try:
        start, end = _section(lines, section)
    except StopIteration:
        if not create_section:
            raise ValueError(f"Missing INI section [{section}]") from None
        if lines and not lines[-1].endswith("\n"):
            lines[-1] += newline
        start = len(lines)
        lines.append(f"[{section}]{newline}")
        end = len(lines)
    for i in range(start + 1, end):
        if lines[i].startswith(name + "="):
            # Use the file's preferred ending on edited keys, as in the replay runner.
            ending = newline if lines[i].endswith("\n") or not create_section else ""
            lines[i] = f"{name}={new}{ending}"
            break
    else:
        last = max(i for i in range(start, end) if lines[i].strip())
        if not lines[last].endswith("\n"):
            lines[last] += newline
        lines.insert(last + 1, f"{name}={new}{newline}")
    write_bytes(path, "".join(lines).encode("utf-8", errors="surrogateescape"))


def set_value(section, name, new):
    set_key(INI, section, name, new)


if __name__ == "__main__":
    if len(sys.argv) == 3:
        print(value(sys.argv[1], sys.argv[2]))
    elif len(sys.argv) == 4:
        set_value(sys.argv[1], sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
