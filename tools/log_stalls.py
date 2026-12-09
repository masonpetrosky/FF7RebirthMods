"""Which of a route run's long frames have a ReShade log line in them, and how long the log's writes took.

  log_stalls.py RUN_DIR... [--over 10] [--slow 4]

RUN_DIR is a folder of tools/route_session.py (route.json, presentmon.csv, reshade.log), such as tools/route_ab.py
makes. ReShade stamps a line before it writes it, and writes it before the call returns (its log file is opened
write-through). So where one thread logs two lines with next to no work between them, the time between their stamps
is the first line's write: 0 ms on an idle disk, 5 to 30 ms while the game streams. The tool knows one such pair
(PAIRS): RenoDX's two lines for each root signature the game creates, the first before the creation and the second
after it, on one of the game's threads. With the Streaming Fix part's CachedLog on, that time is 0 or 1 ms
(StreamingFix/docs/recon.md). Two lines of ours on one thread say nothing of a write: most are a frame apart because
they are written once a frame.

For each run: its frames, the median, the log lines in the route by add-on; each frame --over ms or more above the
median with the log lines in it and the times of the pairs among them; then every pair of --slow ms or more, wherever
in the route.
"""

import argparse
import csv
import json
import re
import statistics
from pathlib import Path

LINE = re.compile(r"^(\d\d):(\d\d):(\d\d):(\d\d\d) \[\s*(\d+)\] \| (\w+)\s*\| (.*)")
# (in the first line, in the same thread's next line): written one right after the other, whatever the add-on does
# in between.
PAIRS = [("OnCreatePipelineLayout", "OnInitPipelineLayout")]


def clock(text):
    hours, minutes, seconds, ms = (int(part) for part in text.split(":"))
    return hours * 3600 + minutes * 60 + seconds + ms / 1000.0


def tag_of(text):
    """The add-on a line is from: "[RenoDX] ..." -> RenoDX; ReShade's own lines -> ReShade."""
    return text[1:].split("]", 1)[0] if text.startswith("[") and "]" in text else "ReShade"


def read_run(run):
    """(frames as (seconds into the route at the present, ms), log lines in the route as (seconds, thread, text))."""
    route = json.loads((run / "route.json").read_text(encoding="utf-8"))
    steps, frequency = route["steps"], route["qpc_frequency"]
    first, last = steps[0]["qpc"][0], steps[-1]["qpc"][1]
    start = clock(steps[0]["start"])
    frames = []
    with open(run / "presentmon.csv", encoding="utf-8-sig", newline="") as file:
        for row in csv.DictReader(file):
            qpc = int(row["TimeInQPC"])
            if first <= qpc <= last:
                frames.append(((qpc - first) / frequency, float(row["MsBetweenPresents"])))
    length = (last - first) / frequency
    lines = []
    for text in (run / "reshade.log").read_text(encoding="utf-8", errors="replace").splitlines():
        match = LINE.match(text)
        if match:
            at = clock(":".join(match.groups()[:4])) - start
            if 0.0 <= at <= length:
                lines.append((at, match.group(5), match.group(7).strip()))
    return frames, lines


def gaps_ms(lines):
    """For each line that is the first of a pair (PAIRS), the time to the same thread's next line, else None."""
    later: dict[str, tuple[float, str]] = {}
    gaps: list[float | None] = [None] * len(lines)
    for index in range(len(lines) - 1, -1, -1):
        at, thread, text = lines[index]
        if thread in later and any(first in text and second in later[thread][1] for first, second in PAIRS):
            gaps[index] = (later[thread][0] - at) * 1000.0
        later[thread] = (at, text)
    return gaps


def report(run, over, slow):
    frames, lines = read_run(run)
    if not frames:
        print(f"== {run.name}: no frame of the route in presentmon.csv")
        return
    median = statistics.median(ms for _at, ms in frames)
    gaps = gaps_ms(lines)
    tags: dict[str, int] = {}
    for _at, _thread, text in lines:
        tags[tag_of(text)] = tags.get(tag_of(text), 0) + 1
    long_frames = [(at, ms) for at, ms in frames if ms >= median + over]
    by_tag = ", ".join(f"{name} {count}" for name, count in sorted(tags.items()))
    print(
        f"== {run.name}: {len(frames)} frames, median {median:.2f} ms, {len(long_frames)} of them {over:g} ms or more "
        f"over it; {len(lines)} log lines in the route ({by_tag})"
    )
    with_line = 0
    for at, ms in long_frames:
        # A frame's work starts about one frame before the present that ends it.
        inside = [
            index for index, line in enumerate(lines) if at - (ms + median) / 1000.0 - 0.005 <= line[0] <= at + 0.005
        ]
        with_line += bool(inside)
        print(
            f"   {at:6.2f} s  {ms:5.1f} ms (+{ms - median:4.1f}): {len(inside)} log lines"
            + (f", the first: {lines[inside[0]][2][:60]}" if inside else "")
        )
        waits = [f"{gaps[index]:.0f}" for index in inside if gaps[index] is not None]
        if waits:
            print(f"             its pairs' times, ms: {' '.join(waits[:16])}")
    print(f"   {with_line} of {len(long_frames)} long frames have a log line in them")
    slow_writes = [
        (lines[index][0], gap, tag_of(lines[index][2]))
        for index, gap in enumerate(gaps)
        if gap is not None and gap >= slow
    ]
    if slow_writes:
        print(
            f"   pairs of {slow:g} ms or more: "
            + ", ".join(f"{at:.2f} s {gap:.0f} ms ({tag})" for at, gap, tag in slow_writes[:24])
            + (f" and {len(slow_writes) - 24} more" if len(slow_writes) > 24 else "")
        )
    else:
        pairs = sum(gap is not None for gap in gaps)
        print(
            f"   no pair of {slow:g} ms or more ({pairs} pairs, the longest "
            f"{max((gap for gap in gaps if gap is not None), default=0.0):.0f} ms)"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("runs", nargs="+", type=Path)
    parser.add_argument("--over", type=float, default=10.0, help="a long frame: this many ms over the run's median")
    parser.add_argument("--slow", type=float, default=4.0, help="a slow write: a pair this many ms apart")
    args = parser.parse_args()
    for run in args.runs:
        report(run, args.over, args.slow)


if __name__ == "__main__":
    main()
