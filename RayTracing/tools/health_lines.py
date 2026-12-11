"""health_lines.py LOG_OR_FOLDER [RUN...]: the add-on's "Health" lines of a log as tables (session 112 on).

The bounce cache's health (src/probes.hlsl, src/path_indirect.hlsl, the add-on's NoteHealth): a line a window (at
the fit pixels our light a pixel against the game's bake, the floor's and the glow pass's parts of it; the cells'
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


# src/addon.cpp's window line and src/addon_passes_gi.cpp's run and frame lines.
WINDOW = pattern(
    "Health: %u frames; at the fit pixels ours %.2f a pixel against the bake's %.2f (a frame's most %.2fx it), the "
    "floor's part %.2f, the glow pass's %.2f; ours past 16x the bake %llu of %llu, the bake ours %llu; the brightest "
    "ours %.0f, bake %.0f, glow %.0f; cells past 8x their last %llu, not finite %llu, the brightest %.0f (an update's "
    "own %.0f: lamps %.0f, glow lights %.0f; its ray's %.0f); emission past 80 %llu, the brightest read %.0f; the "
    "floor's brightest %.0f; runs of lines %u."
)
RUN = pattern(
    "Health: our light at the fit pixels %.2fx the bake, against %.2fx in the frames before: a line a frame from %u "
    "frames before (run %u of at most %u)."
)
FRAME = pattern(
    "Health, %s: frame %u (+%u); at %u fit pixels ours %.2f a pixel, the bake %.2f, the floor's part %.2f, the glow "
    "pass's %.2f; ours past 16x the bake %u, the floor's past 2x %u, the bake ours %u; the brightest ours %.0f, bake "
    "%.0f, glow %.0f; cells %u, past 8x their last %u, not finite %u, the brightest %.0f (an update's own %.0f: lamps "
    "%.0f, glow lights %.0f; its ray's %.0f); emission read %u, past 80 %u, the brightest %.0f; the floor's "
    "brightest %.0f; pre-exposure %.3g."
)
STAMP = re.compile(r"^(\d\d:\d\d:\d\d:\d\d\d)")
WINDOW_HEAD = (
    "  window       frames  ours  bake ratio  most floor  glow  past-16x/pixels  ours-in-bake  ours-max "
    "bake-max glow-max jumped unfin cell-max   direct    lamps    glows  bounced em>80  em-max floor-max runs"
)
FRAME_HEAD = (
    "    when   frame    pixels  ours  bake floor  glow >16x fl>2x ours-b ours-max bake-max glow-max  cells "
    "jumped unfin cell-max   direct    lamps    glows  bounced em-read em>80  em-max floor-max   pre"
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
                f"  {stamp} {int(g[0]):5d} {g[1]:5.2f} {g[2]:5.2f} {ratio:5.2f} {g[3]:5.2f} {g[4]:5.2f} {g[5]:5.2f} "
                f"{int(g[6]):7d}/{int(g[7]):<9d} {int(g[8]):9d} {big(g[9])} {big(g[10])} {big(g[11])} "
                f"{int(g[12]):6d} {int(g[13]):5d} {big(g[14])} {big(g[15])} {big(g[16])} {big(g[17])} {big(g[18])} "
                f"{int(g[19]):5d} {big(g[20], 7)} {big(g[21], 9)} {int(g[22]):4d}"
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
                f"{g[6]:5.2f} {int(g[7]):4d} {int(g[8]):5d} {int(g[9]):6d} {big(g[10])} {big(g[11])} {big(g[12])} "
                f"{int(g[13]):6d} {int(g[14]):6d} {int(g[15]):5d} {big(g[16])} {big(g[17])} {big(g[18])} "
                f"{big(g[19])} {big(g[20])} {int(g[21]):7d} {int(g[22]):5d} {big(g[23], 7)} {big(g[24], 9)} "
                f"{g[25]:.3g}"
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
