"""spike_lines.py LOG [--from HH:MM:SS] [--over MS]: the add-on's "Frame spikes" lines of a log as a table.

A window a line (spikes of presents, their time over the medians, the slowest, the mean; our callbacks' mean and
their most in one present), then each of the window's worst spikes, and its slowest present where that was no spike
(from session 112's build on), with what of our work stood out in its frame (every timed value more than --over ms,
default 1, above the window's mean) and what the capture built in it. The last line counts the listed spikes with
more than half their extra time in our callbacks.

Time spikes with an unfilmed run on the user's own ini (a film slows the game and writes to the disk):
    python ../tools/route_session.py OUT --route "wait:20,w:3.0,w:3.0@13,..."   then   spike_lines.py OUT/reshade.log
"""

import os
import re
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import frame_spikes

HEAD = ["callbacks", "pipelines", "chains", "environment", "draws", "light", "closes", "submissions", "presents"]
# From 2026-12-09 on: the game's pipelines made, and what their shaders cost (common/dxc.hpp).
MADE = ["made", "parses", "parse_ms", "searches", "search_ms"]
REST = [
    "env_blas", "env_ktri", "swaps", "drawn", "built", "refit", "chars", "staged", "staged_mb",
    "GI", "composites", "sun", "local", "AO", "lock_wait", "own", "batch", "scene",
    "gi_setup", "gi_scene", "gi_fit", "gi_lamps", "gi_probes", "gi_pixels", "gi_rest",
]  # fmt: skip
# From session 112 on (R4): the glow lights' learning, after the lamps.
LEARN_AFTER = "gi_lamps"
COUNTS = {"made", "parses", "searches", "env_blas", "env_ktri", "swaps", "drawn", "built", "refit", "chars", "staged",
          "staged_mb"}  # fmt: skip


def values(text: str) -> dict[str, float]:
    """The numbers of one "callbacks ... the rest" stretch, by name."""
    names = HEAD + (MADE if "pipelines made" in text else []) + REST
    if "glow lights' learning" in text:
        names.insert(names.index(LEARN_AFTER) + 1, "gi_learn")
    numbers = [float(x) for x in re.findall(r"-?\d+\.?\d*", text)]
    return dict(zip(names, numbers, strict=False))


def main() -> None:
    path = sys.argv[1]
    start = sys.argv[sys.argv.index("--from") + 1] if "--from" in sys.argv else ""
    over = float(sys.argv[sys.argv.index("--over") + 1]) if "--over" in sys.argv else 1.0
    total_spikes = total_presents = ours = 0
    total_over = 0.0
    with open(path, encoding="utf-8", errors="replace") as log:
        lines = [line for line in log if "Frame spikes: " in line]
    for line in lines:
        at = line.find("Frame spikes: ")
        stamp = re.search(r"\d\d:\d\d:\d\d", line)
        when = stamp.group(0) if stamp else ""
        if start and when < start:
            continue
        head = frame_spikes.window(line)
        if head is None:
            print(when, line[at : at + 120])
            continue
        mean_at = line.find("A present's work, the mean: ")
        body, _, slowest = line[mean_at:].partition(" The slowest present, no spike: ")
        parts = re.split(r" A spike of ", body)
        mean_text, _, most_text = parts[0].split(": ", 1)[1].partition(" The most in one present: ")
        mean = values(mean_text)
        most = re.search(r"our callbacks ([\d.]+) ms, of them the pipelines' ([\d.]+) ms", most_text)
        total_spikes += int(head["late"])
        total_presents += int(head["presents"])
        total_over += head["late ms"]
        print(
            f"{when}  {head['late']:>3.0f} of {head['presents']:>4.0f} presents late, {head['late ms']:>5.0f} ms over, "
            f"slowest {head['slowest']:7.1f}, mean {head['mean']:5.2f} | our callbacks {mean['callbacks']:.2f} "
            f"(env {mean['environment']:.2f} draws {mean['draws']:.2f} light {mean['light']:.2f} closes "
            f"{mean['closes']:.2f})"
            + (f", the most in a present {most.group(1)} (pipelines {most.group(2)})" if most else "")
        )
        for part in parts[1:] + ([slowest] if slowest else []):
            m = re.match(r"([\d.]+) ms \(median ([\d.]+)\) ([\d.]+) s ago: (.*)", part)
            if m is None:
                continue
            kind = "slowest, no spike" if part is slowest else "spike"
            v = values(m.group(4))
            stood = [
                f"{name} {v[name]:.1f}"
                for name in HEAD + MADE + REST
                if name not in COUNTS and name in v and v[name] > mean.get(name, 0) + over
            ]
            extra = float(m.group(1)) - float(m.group(2))
            mine = v["callbacks"] - mean["callbacks"]
            ours += part is not slowest and mine > 0.5 * extra
            print(
                f"      {kind:>17} {float(m.group(1)):7.1f} ms (median {float(m.group(2)):5.1f}), callbacks "
                f"{v['callbacks']:6.2f}"
                f" | built {v['built']:.0f} refit {v['refit']:.0f} chars {v['chars']:.0f} staged {v['staged']:.0f}"
                f" env {v['env_blas']:.0f} pipelines {v.get('made', 0):.0f} | "
                + (", ".join(stood) if stood else "nothing of ours stood out")
            )
    print(
        f"in all: {total_spikes} of {total_presents} presents late, {total_over:.0f} ms over the medians; of the "
        f"listed spikes, {ours} with more than half their extra time in our callbacks"
    )


if __name__ == "__main__":
    main()
