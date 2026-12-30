"""Join sparse-buffer callbacks to mesh observations. Stamps describe CPU observation order only."""

import argparse
import re
import struct
from collections import Counter, defaultdict
from pathlib import Path
from typing import NamedTuple

# Window and Event in RayTracing/src/geometry/mesh_views.hpp. Stamps increase across all lists.
ROW = struct.Struct("<5Q2I")
MAGIC = 0x3156554D
BARRIER, READ, WRITE, SUBMIT, CREATE, DESTROY = range(1, 7)


class Event(NamedTuple):
    stamp: int
    recording: int
    generation: int
    a: int
    b: int
    action: int
    detail: int


def load(folder: Path, text: str):
    windows = re.findall(r"Mesh transfer window (\d+) events (\d+) dropped (\d+)", text)
    if not windows:
        raise ValueError("No transfer windows")
    last = barriers = transfers = 0
    submissions: dict[int, list[Event]] = defaultdict(list)
    streams: dict[int, list[Event]] = defaultdict(list)
    for number, (index, count, lost) in enumerate(windows, 1):
        data = (folder / f"transfers-{number}.muv").read_bytes()
        end, seq, n, nb, nt, magic, dropped = ROW.unpack_from(data)
        if (seq, n, magic) != (number, int(count), MAGIC) or int(index) != number or len(data) != (n + 1) * ROW.size:
            raise ValueError(f"Missing or truncated transfer window {number}")
        if int(lost) or dropped or end < last:
            raise ValueError(f"Lost events or reversed stamps in window {number}")
        for raw in ROW.iter_unpack(memoryview(data)[ROW.size :]):
            event = Event(*raw)
            if not last < event.stamp <= end or not BARRIER <= event.action <= DESTROY:
                raise ValueError(f"Bad event in window {number}")
            last = event.stamp
            if event.action == SUBMIT:
                submissions[event.recording].append(event)
            else:
                streams[event.generation].append(event)
        last = end
        barriers += nb
        transfers += nt
    print(f"{len(windows)} windows, {barriers} barriers, {transfers} transfers observed across all resources")
    if not barriers or not transfers:
        raise ValueError("Barrier or transfer callbacks absent")
    return streams, submissions


def describe(event: Event):
    if event.action == BARRIER:
        return f"barrier {event.a:#x}->{event.b:#x}"
    op = "write" if event.action == WRITE else "read"
    return f"{op} [{event.a},{event.a + event.b if event.b else '?'})"


def overlap(event: Event, limit: int) -> str:
    # The exclusive end bounds ALL indices. Interior holes are unknown without a page mask.
    if event.action != WRITE:
        return ""
    return f" outside [0,{limit})" if event.a >= limit else f" possible overlap [0,{limit})"


def observation(rest: str, frame: str, submissions: dict[int, list[Event]]):
    stamps = re.search(r" trace (\d+)/(\d+)/(\d+)$", rest)
    views = re.findall(
        r"(pos|uv) \w+/\w+@(\d+) fmt \d+ offset 0 raw \d+ capacity (\d+) base \w+ sparse 1 live 1/1", rest
    )
    if not stamps or [v[0] for v in views] != ["pos", "uv"]:
        raise ValueError(f"Missing ordered sparse views at {frame}")
    vertex_range = re.search(r"tile \[(\d+),(\d+)\) hash \d+ end (\d+)", rest)
    if not vertex_range:
        raise ValueError(f"Missing GPU range at {frame}")
    low, high, end = map(int, vertex_range.groups())
    if not 0 <= low < high <= end:
        raise ValueError(f"Invalid GPU range at {frame}")
    recording, draw, replay = map(int, stamps.groups())
    sent = submissions.get(recording, [])
    if len(sent) != 1 or not 0 < recording <= draw < replay < sent[0].stamp:
        raise ValueError(f"Unordered or ambiguous submission for recording {recording} at {frame}")
    submit = sent[0]
    return views, low, high, end, recording, draw, replay, submit


# Saved Kalm base mesh shaders, captures/basepass_f8775/eid_*/shader_Mesh.{bin,txt}.
# Identify actual address arithmetic by shader, never by the amount of padding in the view.
UV_BYTES = {
    "1ba4e94389b0a05a5cb63efe88262ba4": 4,  # event 11450, vertex
    "02fee41a3fe1dd139a7688e274a1609b": 4,  # event 11650, vertex
    "d90173eec359f8697a78aa9eda16aa4a": 8,  # event 11682, 2 * vertex and 2 * vertex + 1
}


def merged(intervals: list[tuple[int, int]]) -> list[tuple[int, int]]:
    result: list[tuple[int, int]] = []
    for a, b in sorted(intervals):
        if result and result[-1][1] >= a:
            result[-1] = result[-1][0], max(b, result[-1][1])
        elif b > a:
            result.append((a, b))
    return result


def uploads(events: list[Event], submissions: dict[int, list[Event]]):
    by_submit: dict[int, list[tuple[int, int]]] = defaultdict(list)
    for event in events:
        if event.action == WRITE and event.b:
            for submit in submissions.get(event.recording, []):
                by_submit[submit.stamp].append((event.a, event.a + event.b))
    return {stamp: merged(parts) for stamp, parts in by_submit.items()}


def paired(positions, uvs) -> tuple[int, int, int]:
    """Complete position triples written, and how many have UVs in that same submission at each stride."""
    counts = [0, 0, 0]
    for stamp, parts in positions.items():
        for a, b in parts:
            first, end = (a + 11) // 12, b // 12
            counts[0] += max(0, end - first)
            for lo, hi in uvs.get(stamp, []):
                for index, size in enumerate((4, 8), 1):
                    counts[index] += max(0, min(end, hi // size) - max(first, (lo + size - 1) // size))
    return counts[0], counts[1], counts[2]


def mesh_shader(rest: str) -> str:
    shader = re.search(r" shader ([a-f0-9]{32}) trace ", rest)
    return shader[1] if shader else "unrecorded"


def layouts(rows, streams, submissions, target, details):
    groups: dict[tuple[str, int, int, str], list[tuple[str, int, set[int]]]] = defaultdict(list)
    for key, frame, _, _, rest in rows:
        views, low, high, end, _, draw, _, _ = observation(rest, frame, submissions)
        digest = mesh_shader(rest)
        groups[key, int(views[0][1]), int(views[1][1]), digest].append((frame, draw, {low, high - 1, end - 1}))
    for (key, pos, uv, digest), seen in sorted(groups.items()):
        pu, uu = uploads(streams[pos], submissions), uploads(streams[uv], submissions)
        total, one, two = paired(pu, uu)
        layout = UV_BYTES.get(digest)
        line = (
            f"{key} shader {digest}, UV bytes per vertex {layout or 'unknown'}, {len(seen)} observations, "
            f"same submission coverage at 4/8 bytes {one}/{two} of {total}"
        )
        details.append(line)
        if key == target:
            print(line)
        for frame, draw, indices in seen:
            for vertex in sorted(indices):
                found = []
                for stride in (4, 8):
                    found.append(
                        any(
                            stamp < draw and lo <= vertex * stride and (vertex + 1) * stride <= hi
                            for stamp, parts in uu.items()
                            for lo, hi in parts
                        )
                    )
                if not found[0] or (layout == 8 and not found[1]):
                    details.append(f"{frame} {key} vertex {vertex} prior 4/8 byte uploads {found[0]}/{found[1]}")


def inspect(folder: Path, text: str, fingerprint: str, after: str = "") -> bool:
    streams, submissions = load(folder, text)
    # Keep all prior submissions even when the base observations must be after F2.
    if after:
        text = text.partition(after)[2]
    rows = re.findall(
        r"Mesh views ([0-9a-f]{16}) at present (\d+) base element (\d+) stored ([1-9]\d*) stale 0 ([^\r\n]+)", text
    )
    if not rows:
        raise ValueError("No completed base observations")
    counts: Counter[tuple[str, str]] = Counter()
    targets: dict[str, set[int]] = defaultdict(set)
    details = []
    for key, frame, element, stored, rest in rows:
        views, low, high, end, recording, draw, replay, submit = observation(rest, frame, submissions)
        # Traces before shader recording measured only the original single-pair gather.
        digest = mesh_shader(rest)
        if digest != "unrecorded" and digest not in UV_BYTES:
            raise ValueError(f"Unverified base mesh UV layout at {frame}: {digest}")
        for label, gen, capacity in views:
            generation = int(gen)
            history = streams.get(generation, [])
            if not history or history[0].action != CREATE or history[0].stamp >= draw or history[0].a != int(capacity):
                raise ValueError(f"No matching allocation for {label} generation {gen} at {frame}")
            if key == fingerprint:
                targets[label].add(generation)
            stride = 12 if label == "pos" else UV_BYTES.get(digest, 4)
            limit = end * stride
            # Only these vertices are known to have been read. Check prior submissions,
            # without assuming they finished or that every byte inside the bounds was needed.
            pending = {low, high - 1, end - 1}
            for event in history:
                if event.action == DESTROY and event.stamp < submit.stamp:
                    raise ValueError(f"Destroyed {label} generation {gen} before submission at {frame}")
                if event.action not in (BARRIER, READ, WRITE):
                    continue
                if event.recording == recording:
                    phase = "before" if event.stamp < draw else "between" if event.stamp < replay else "after"
                    counts[label, phase] += 1
                    if phase == "between" or key == fingerprint:
                        details.append(
                            f"{frame} {key} e{element} t{stored} {label}@{gen} list {recording} "
                            f"{draw}/{replay}/{submit.stamp} {phase} {event.stamp} {describe(event)}{overlap(event, limit)}"
                        )
                else:
                    # Separate recording overlap from submission overlap. Neither determines GPU ordering.
                    if draw < event.stamp < replay:
                        counts[label, "other recording"] += 1
                    for other in submissions.get(event.recording, []):
                        if event.action == WRITE and other.stamp < draw and pending:
                            pending = {i for i in pending if not event.a <= i * stride <= event.a + event.b - stride}
                        if draw < other.stamp < submit.stamp:
                            queue = "same queue" if other.a == submit.a else "other queue"
                            counts[label, queue] += 1
                            details.append(
                                f"{frame} {key} {label}@{gen} {queue} submission {other.stamp} "
                                f"list {event.recording} {describe(event)}{overlap(event, limit)}"
                            )
            if pending:
                counts[label, "no prior copy at an endpoint"] += 1
                details.append(f"{frame} {key} {label}@{gen} no observed pre-draw upload for {sorted(pending)}")
    if not targets:
        raise ValueError(f"No trace for {fingerprint}")
    print(f"Ordered mesh observations {len(rows)}, event/observation pairs {dict(counts)}")
    for label, generations in targets.items():
        for gen in sorted(generations):
            history = streams[gen]
            kinds = Counter(e.action for e in history)
            print(
                f"{fingerprint} {label}@{gen} initial {history[0].b:#x}, lifetime observed "
                f"{kinds[BARRIER]} barriers, {kinds[READ]} sources, {kinds[WRITE]} destinations"
            )
            for event in history:
                if event.action in (BARRIER, READ, WRITE):
                    queues = [(s.stamp, hex(s.a), s.b) for s in submissions.get(event.recording, [])]
                    details.append(
                        f"{label}@{gen} {event.stamp} list {event.recording} {describe(event)} submissions {queues}"
                    )
    layouts(rows, streams, submissions, fingerprint, details)
    (folder / "mesh-events.txt").write_text("\n".join(details), encoding="utf-8")
    return True


def check(folder: Path, fingerprint: str, after: str = "") -> bool:
    try:
        return inspect(folder, (folder / "ReShade.log").read_text(encoding="utf-8"), fingerprint, after)
    except (OSError, ValueError, struct.error) as exc:
        print(f"Transfer trace incomplete: {exc}")
        return False


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("fingerprint")
    args = parser.parse_args()
    raise SystemExit(0 if check(args.folder, args.fingerprint) else 1)
