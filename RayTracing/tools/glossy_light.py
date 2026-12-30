"""glossy_light.py RESHADE_LOG [SETTLE_SECONDS]: the light ledger of the characters' glossy hold over a filmed run.

Sums the add-on's "Glossy light" lines (each: 64 frames; src/water/reflections.hpp, LightSums) that lie within the log's
last frame capture, from SETTLE_SECONDS (default 1.6) after its start (a line's frames end at its time): the traced
level, the means kept against it (a hold that loses or invents light shows here: 1.000 keeps what the rays bring), the
means' change a frame, and the rays' pixels / light by their brightness against the mean kept.
"""

import re
import sys

ENDS = ("Frame capture cancelled", "Frame capture finished", "Frame capture done")
LINE = re.compile(
    r"Glossy light, (\d+) frames, (\d+) pixels a frame: traced ([\d.]+), the means kept ([\d.]+) \(([\d.]+) of it\), "
    r"their change a frame ([\d.]+)%"
)
BINS = re.compile(r"(none kept|to 4x|to 16x|to 64x|to 256x|to 1024x|over) ([\d.]+)% / ([\d.]+)%")


def seconds(clock: str) -> float:
    """A log line's HH:MM:SS:mmm as seconds."""
    h, m, s, ms = clock.split(":")
    return int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000


def main() -> None:
    settle = float(sys.argv[2]) if len(sys.argv) > 2 else 1.6
    start = end = None
    rows: list[tuple[int, float, float, float, float, list[tuple[str, str, str]]]] = []
    with open(sys.argv[1], encoding="utf-8", errors="replace") as log:
        for line in log:
            stamp = re.match(r"(\d\d:\d\d:\d\d:\d\d\d) ", line)
            if not stamp:
                continue
            t = seconds(stamp.group(1))
            if "Frame capture started" in line:
                start, end, rows = t, None, []
            elif any(text in line for text in ENDS):
                end = t if end is None else end
            elif "Glossy light, " in line and start is not None and end is None and t >= start + settle:
                g = LINE.search(line)
                bins = BINS.findall(line)
                if g and len(bins) == 7:
                    rows.append((int(g.group(1)), float(g.group(2)), float(g.group(3)), float(g.group(4)),
                                 float(g.group(6)), bins))  # fmt: skip
    if not rows:
        print("  no Glossy light line within a frame capture")
        return
    frames = sum(r[0] for r in rows)
    pixels = sum(r[0] * r[1] for r in rows)
    traced_sum = sum(r[0] * r[1] * r[2] for r in rows)
    kept_sum = sum(r[0] * r[1] * r[3] for r in rows)
    traced, kept = traced_sum / pixels, kept_sum / pixels
    change = sum(r[0] * r[1] * r[3] * r[4] for r in rows) / kept_sum
    print(
        f"  {len(rows)} lines, {frames} frames, {pixels / frames:.0f} pixels a frame: traced {traced:.5f}, kept "
        f"{kept:.5f} = {kept / traced:.3f} of it, change a frame {change:.2f}%"
    )
    print("  kept / traced line by line:", " ".join(f"{r[3] / r[2]:.2f}" for r in rows))
    out = []
    for k, name in enumerate(b[0] for b in rows[0][5]):
        share = sum(r[0] * r[1] * float(r[5][k][1]) for r in rows) / pixels
        light = sum(r[0] * r[1] * r[2] * float(r[5][k][2]) for r in rows) / traced_sum
        out.append(f"{name} {share:.3f}% / {light:.1f}%")
    print("  rays, pixels / light:", ", ".join(out))


if __name__ == "__main__":
    main()
