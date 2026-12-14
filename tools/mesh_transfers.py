"""Join sparse-buffer callbacks to mesh observations. Stamps describe CPU observation order only."""

import argparse
import re
import struct
from collections import Counter, defaultdict
from pathlib import Path
from typing import NamedTuple

# Window and Event in RayTracing/src/mesh_views.hpp. Stamps increase across all lists.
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
        stamps = re.search(r" trace (\d+)/(\d+)/(\d+)$", rest)
        views = re.findall(
            r"(pos|uv) \w+/\w+@(\d+) fmt \d+ offset 0 raw \d+ capacity (\d+) base \w+ sparse 1 live 1/1", rest
        )
        if not stamps or [v[0] for v in views] != ["pos", "uv"]:
            raise ValueError(f"Missing ordered sparse views at {frame}")
        recording, draw, replay = map(int, stamps.groups())
        sent = submissions.get(recording, [])
        if len(sent) != 1 or not 0 < recording <= draw < replay < sent[0].stamp:
            raise ValueError(f"Unordered or ambiguous submission for recording {recording} at {frame}")
        submit = sent[0]
        for label, gen, capacity in views:
            generation = int(gen)
            history = streams.get(generation, [])
            if not history or history[0].action != CREATE or history[0].stamp >= draw or history[0].a != int(capacity):
                raise ValueError(f"No matching allocation for {label} generation {gen} at {frame}")
            if key == fingerprint:
                targets[label].add(generation)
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
                            f"{draw}/{replay}/{submit.stamp} {phase} {event.stamp} {describe(event)}"
                        )
                else:
                    # Separate recording overlap from submission overlap. Neither determines GPU ordering.
                    if draw < event.stamp < replay:
                        counts[label, "other recording"] += 1
                    for other in submissions.get(event.recording, []):
                        if draw < other.stamp < submit.stamp:
                            queue = "same queue" if other.a == submit.a else "other queue"
                            counts[label, queue] += 1
                            details.append(
                                f"{frame} {key} {label}@{gen} {queue} submission {other.stamp} "
                                f"list {event.recording} {describe(event)}"
                            )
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
