"""health_lines.py LOG_OR_FOLDER [RUN...]: the add-on's "Health" lines of a log as tables (session 112 on).

The bounce cache's health (src/probes.hlsl, src/path_indirect.hlsl, the add-on's NoteHealth): a line a window (at
the sampled pixels our light a pixel against the game's bake, the glow pass's part of it; the cells'
updates: their brightest, their own direct light, the lamps' and the glow lights' in it, their ray's bounce; the
emission taken in), then each run of a line a frame around a jump of our light against the bake: from 60 frames
before it to 120 after the last. A term that runs away shows first in its own column (2026-12-11: the glow lights',
docs/recon.md, "The picture gone white").

    python tools/health_lines.py OUT/reshade.log
    python tools/health_lines.py AB_FOLDER [RUN...]      (a ../tools/route_ab.py folder: AB_FOLDER/<run>/reshade.log)
"""

import os
import re
import sys
from pathlib import Path


def pattern(text: str) -> re.Pattern[str]:
    """A printf format as a regular expression: each %u, %llu, %.Nf, %.Ng and %s a group."""
    out = ""
    for part in re.split(r"(%llu|%u|%\.\d[fg]|%s)", text):
        if part in ("%u", "%llu"):
            out += r"(\d+)"
        elif part == "%s":
            out += r"(\w+)"
        elif part.startswith("%."):
            out += r"([-+0-9.eEinfa]+)"
        else:
            out += re.escape(part)
    return re.compile(out)


def format_of(source: str, start: str) -> re.Pattern[str]:
    """The line of the add-on's that starts with these words, by the format it is printed with in `source`."""
    joined = re.sub(r'"\s*\n\s*"', "", (SOURCES / source).read_text(encoding="utf-8"))
    found = re.search('"(' + re.escape(start) + '[^"]*)"', joined)
    if found is None:
        raise ValueError(f"src/{source} writes no line that starts {start!r}")
    return pattern(found.group(1))


SOURCES = Path(__file__).resolve().parents[1] / "src"
WINDOW = format_of("addon.cpp", "Health: %u frames; ")
RUN = format_of("addon_passes_gi.cpp", "Health: our light at the ")
FRAME = format_of("addon_passes_gi.cpp", "Health, %s: frame ")
STAMP = re.compile(r"^(\d\d:\d\d:\d\d:\d\d\d)")
WINDOW_HEAD = (
    "  window       frames  ours  bake ratio  most  glow  past-16x/pixels  ours-in-bake  ours-max "
    "bake-max glow-max jumped unfin cell-max   direct    lamps    glows  bounced em>80  em-max runs"
)
FRAME_HEAD = (
    "    when   frame    pixels  ours  bake  glow >16x ours-b ours-max bake-max glow-max  cells "
    "jumped unfin cell-max   direct    lamps    glows  bounced em-read em>80  em-max   pre"
)


def big(x: float, width: int = 8) -> str:
    """A light: whole nits while it fits the column, else in powers of ten (a runaway's 10^20 stays one column)."""
    return f"{x:{width}.0f}" if abs(x) < 10 ** (width - 1) else f"{x:{width}.2g}"


def table(path: str) -> None:
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    print(WINDOW_HEAD)
    for line in lines:
        t = STAMP.match(line)
        stamp = t.group(1) if t else "?"
        m = WINDOW.search(line)
        if m:
            g = [float(x) for x in m.groups()]
            ratio = g[1] / g[2] if g[2] > 0 else 0.0
            print(
                f"  {stamp} {int(g[0]):5d} {g[1]:5.2f} {g[2]:5.2f} {ratio:5.2f} {g[3]:5.2f} {g[4]:5.2f} "
                f"{int(g[5]):7d}/{int(g[6]):<9d} {int(g[7]):9d} {big(g[8])} {big(g[9])} {big(g[10])} "
                f"{int(g[11]):6d} {int(g[12]):5d} {big(g[13])} {big(g[14])} {big(g[15])} {big(g[16])} {big(g[17])} "
                f"{int(g[18]):5d} {big(g[19], 7)} {int(g[20]):4d}"
            )
            continue
        m = RUN.search(line)
        if m:
            print(
                f"  {stamp} a run: ours {m.group(1)}x the bake against {m.group(2)}x before; from {m.group(3)} "
                f"frames before (run {m.group(4)} of at most {m.group(5)})"
            )
            print(FRAME_HEAD)
            continue
        m = FRAME.search(line)
        if m:
            g = [float(x) for x in m.groups()[1:]]
            span = f"+{int(g[1])}" if g[1] != 1 else ""
            print(
                f"    {m.group(1)[:6]:6s} {int(g[0]):5d}{span:3s} {int(g[2]):6d} {g[3]:5.2f} {g[4]:5.2f} {g[5]:5.2f} "
                f"{int(g[6]):4d} {int(g[7]):6d} {big(g[8])} {big(g[9])} {big(g[10])} "
                f"{int(g[11]):6d} {int(g[12]):6d} {int(g[13]):5d} {big(g[14])} {big(g[15])} {big(g[16])} "
                f"{big(g[17])} {big(g[18])} {int(g[19]):7d} {int(g[20]):5d} {big(g[21], 7)} {g[22]:.3g}"
            )


def main() -> None:
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    where = sys.argv[1]
    if os.path.isfile(where):
        table(where)
        return
    runs = sys.argv[2:] or sorted(d for d in os.listdir(where) if os.path.isfile(os.path.join(where, d, "reshade.log")))
    for run in runs:
        print(f"== {run}")
        table(os.path.join(where, run, "reshade.log"))


if __name__ == "__main__":
    main()
