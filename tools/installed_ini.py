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

INI = os.path.join(GAME_DIR, "FF7RebirthMods.ini")
RAY_TRACING = "FF7RebirthRayTracing"


def _lines():
    """The lines, each with its own line ending (a hand-edited file mixes them: on 2026-12-08 that made one "line" of
    three), and the file's usual ending."""
    text = open(INI, encoding="utf-8", errors="replace", newline="").read()
    return re.findall(r"[^\n]*\n|[^\n]+$", text), "\r\n" if "\r\n" in text else "\n"


def _section(lines, section):
    """The section's first line's index and the one after its last."""
    start = next(i for i, line in enumerate(lines) if line.strip() == f"[{section}]")
    end = next((i for i in range(start + 1, len(lines)) if lines[i].startswith("[")), len(lines))
    return start, end


def value(section, name):
    lines, _ = _lines()
    start, end = _section(lines, section)
    for line in lines[start + 1 : end]:
        if line.startswith(name + "="):
            return line[len(name) + 1 :].strip()
    return ""


def set_value(section, name, new):
    lines, newline = _lines()
    start, end = _section(lines, section)
    for i in range(start + 1, end):
        if lines[i].startswith(name + "="):
            lines[i] = f"{name}={new}{newline}"
            break
    else:
        last = max(i for i in range(start, end) if lines[i].strip())  # before the blank lines that end the section
        if not lines[last].endswith("\n"):
            lines[last] += newline
        lines.insert(last + 1, f"{name}={new}{newline}")
    open(INI, "w", encoding="utf-8", newline="").write("".join(lines))


if __name__ == "__main__":
    if len(sys.argv) == 3:
        print(value(sys.argv[1], sys.argv[2]))
    elif len(sys.argv) == 4:
        set_value(sys.argv[1], sys.argv[2], sys.argv[3])
    else:
        sys.exit(__doc__)
