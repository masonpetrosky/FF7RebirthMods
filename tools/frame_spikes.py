"""The ray tracing's "Frame spikes" log line, read: RayTracing/src/addon/addon_diagnostics.cpp writes one a ten-second window (its
presents, those that came late, their time over the medians before them, the slowest, the mean). One reader for the
tools that time a run by it (route_session.py, route_ab.py, RayTracing/tools/spike_lines.py); tools/check_contracts.py
holds this reader and the add-on's wording together.
"""

import re

# The line's fixed words as the source writes them (the format string, its literals joined).
SOURCE = "RayTracing/src/addon/addon_diagnostics.cpp"
WORDS = (
    "Frame spikes: %zu of %zu presents came later than ",
    "(their time over those medians %.0f ms in all; the slowest present %.1f ms, the mean %.2f)",
)
HEAD = re.compile(
    r"Frame spikes: (\d+) of (\d+) presents came later than .*?\(their time over those medians (\d+) ms in all; "
    r"the slowest present ([\d.]+) ms, the mean ([\d.]+)\)"
)


def window(line: str) -> dict[str, float] | None:
    """One line's window: "late" presents of "presents", their "late ms" over the medians, the "slowest" present and
    the "mean" one in ms; None when the line is no such line."""
    head = HEAD.search(line)
    if head is None:
        return None
    return {
        "late": int(head.group(1)),
        "presents": int(head.group(2)),
        "late ms": float(head.group(3)),
        "slowest": float(head.group(4)),
        "mean": float(head.group(5)),
    }


def windows(text: str) -> list[dict[str, float]]:
    """Every window of a log's text, in order."""
    return [found for found in map(window, text.splitlines()) if found is not None]


def sample() -> str:
    """The line's head as the source's words print it, for the contract check."""
    numbers = {"%zu": "3", "%.0f": "37", "%.1f": "39.3", "%.2f": "17.52"}
    return re.sub(
        r"%zu|%\.\df", lambda spec: numbers[spec.group(0)], WORDS[0] + "1.6x the median of the 31 " + WORDS[1]
    )
