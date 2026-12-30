"""What the game's threads did inside a route's slow frames.

cpu_hitches.py PREFIX RUN_DIR [--over MS] [--build DLL] [--top N] [--threads N] [--frames N] [--waits] [--budget]
               [--game THREAD] [--under RVA]

PREFIX is the output prefix of a build/cpu_sampler.exe sampling that ran while route_session.py played the route (its
_times.tsv dates each sample by the performance counter); RUN_DIR is that run's OUT_DIR (presentmon.csv, route.json).
A frame is slow when it runs over the route's median by --over ms or more (12). Printed:
- each slow frame (the --frames slowest; 8): its time and step, then per thread the milliseconds it ran in the frame
  by owner (cpu_profile.py's owners: a driver call counts for whoever made it) beside the same thread's milliseconds
  in an ordinary frame (within 3 ms of the median);
- all slow frames together against the ordinary ones, per owner: what grew;
- with --build (a build of our add-on with its PDB beside it, e.g. build\\Combined\\FF7RebirthMods.addon64): the
  add-on's time in the slow frames by the callback it entered through (its outermost function on the stack) and by
  its innermost function, each beside an ordinary frame's;
- with --waits, for a sampling made with cpu_sampler.exe --watch: under each slow frame listed, the watched threads'
  time lines (from..to ms into the frame, the share of it the thread ran, the stack leaf first) and, under a wait for
  a critical section, the thread that held it with what that thread was doing in the same tick (up to four owners);
- with --budget, for the same kind of sampling: the watched threads' milliseconds a frame by what they ran or waited
  for, in the slow frames beside the ordinary ones;
- with --game THREAD (a name as the frames list it, e.g. "thread #0", the game thread): the game's own functions on
  that thread, each counted wherever it is on a sample's stack (so a caller holds its callees' time), in the slow
  frames beside the ordinary ones: what of the game's own work grew (session 112: four functions that ran only in
  the ship's hall's slow frames, `RayTracing/docs/recon.md`);
- with --under RVA (one of the game's frames as --game prints it, e.g. f8ed6e: a call's return address): on any
  thread, the frames below it on a sample's stack (its callees: the game's as RVAs, another module's as
  module!offset or an export's name), each counted once a sample, in the slow frames beside the ordinary ones, and
  the threads it ran on. Each listed slow frame shows the first and last matching sample, the number of threads
  and the sample counts by immediate callee. These counts include waits. The times locate samples within the frame,
  without assuming one task ran continuously or adding up the time of parallel workers.
The game's frames print as RVAs, or by name where tools/cpu_tools/game_symbols.tsv knows them (for one build of the game).
A thread asleep through a sampling interval gets no sample unless it is watched, so an unwatched thread that mostly
waited shows few milliseconds: the frame's time is then on the thread that ran, or on what a watched thread waited
for. Sampling slows the game a little: count slow frames in runs without it.
"""

import argparse
import bisect
import collections
import csv
import itertools
import json
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from cpu_tools.cpu_profile import load_modules, load_symbols, owner_of

ORDINARY_MS = 3.0  # a frame within this of the median is an ordinary one
GAME_EXE = "ff7rebirth_.exe"
GAME_SYMBOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "game_symbols.tsv")
PLUMBING = ("ntdll", "kernelbase", "kernel32")  # a wait's own frames: they say nothing about what is waited for
SAME_TICK = 0.004  # seconds: a lock owner's sample belongs to the waiter's tick when it follows this closely


def load_samples(prefix):
    """The samples in time order: (performance counter, thread id, weight, frames leaf first); the sampling rate."""
    hz = 1000.0
    stacks = []
    for line in open(prefix + "_stacks.tsv", encoding="utf-8"):
        if line.startswith("#"):
            hz = float(line.split(" Hz")[0].split()[-1])
            continue
        tid, weight, stack = line.rstrip("\n").split("\t")
        stacks.append((tid, float(weight), stack.split(";") if stack else []))
    if not os.path.exists(prefix + "_times.tsv"):
        sys.exit(f"{prefix}_times.tsv is missing: sample with a cpu_sampler.exe built since 2026-12-09")
    times = [int(line) for line in open(prefix + "_times.tsv", encoding="utf-8") if not line.startswith("#")]
    if len(times) != len(stacks):
        sys.exit(f"{len(times)} times for {len(stacks)} stacks: not one sampling's files")
    if any(a > b for a, b in itertools.pairwise(times)):
        sys.exit(f"{prefix}_times.tsv: samples out of time order")
    return [(t, *s) for t, s in zip(times, stacks)], hz


def load_presents(run_dir):
    """The route's frames from PresentMon: (the present before's counter, this one's, frame ms), the step of each."""
    route = json.load(open(os.path.join(run_dir, "route.json"), encoding="utf-8"))
    steps = route["steps"]
    first, last = steps[0]["qpc"][0], steps[-1]["qpc"][1]
    rows = list(
        csv.DictReader(
            open(os.path.join(run_dir, "presentmon.csv"), newline="", encoding="utf-8-sig", errors="replace")
        )
    )
    frames = []
    for before, row in itertools.pairwise(rows):
        start, end = int(before["TimeInQPC"]), int(row["TimeInQPC"])
        if first <= end <= last:
            frames.append((start, end, float(row["MsBetweenPresents"])))

    def step_of(counter):
        for k, step in enumerate(steps):
            if step["qpc"][0] <= counter <= step["qpc"][1]:
                return f"step {k} ({step['step']}) {(counter - step['qpc'][0]) / route['qpc_frequency']:.2f} s in"
        return "between steps"

    return frames, step_of


def load_threads(prefix):
    """Thread id -> name ("thread #N" for an unnamed one, N as --watch counts); the ids of the watched threads."""
    names, copies = {}, {}
    for line in open(prefix + "_threads.tsv", encoding="utf-8", errors="replace").read().splitlines()[1:]:
        parts = line.split("\t")
        names[parts[1]] = parts[2] or f"thread #{parts[0]}"
        if len(parts) >= 8:
            copies[parts[1]] = int(parts[7])
    # A watched thread's stack was copied at every tick the sampler kept up with (with many watched it falls behind
    # its rate: 19,366 of 23,493 ticks with 33 on 2026-12-09); any other's only while it ran.
    most = max(copies.values(), default=0)
    watched = {tid for tid, copied in copies.items() if most and copied >= 0.98 * most}
    return names, watched


def load_waits(prefix):
    """Sample index (_stacks.tsv's order) -> (the owner's thread id, the critical section's address)."""
    waits = {}
    if os.path.exists(prefix + "_waits.tsv"):
        for line in open(prefix + "_waits.tsv", encoding="utf-8").read().splitlines()[1:]:
            sample, _tid, owner, lock = line.split("\t")
            waits[int(sample)] = (owner, lock)
    return waits


class Labels:
    """Names for stack frames: an export's, a known game function's (game_symbols.tsv), else module!offset; the
    game's own frames print as bare RVAs."""

    def __init__(self, prefix, modules, symbols):
        self.modules, self.symbols = modules, symbols
        self.game = {index for index, (_, name) in modules.items() if name.lower() == GAME_EXE}
        self.known: dict[str, str] = {}  # "module index:offset" -> name; "~name" is plumbing
        size, rows = "", []
        for line in open(GAME_SYMBOLS, encoding="utf-8").read().splitlines():
            if line.startswith("# image size:"):
                size = line.split(":")[1].strip()
            elif line and not line.startswith("#"):
                rva, name = line.split("\t")[:2]
                rows.append((rva, name))
        for line in open(prefix + "_modules.tsv", encoding="utf-8").read().splitlines()[1:]:
            index, _base, module_size, _system, path = line.split("\t", 4)
            if os.path.basename(path).lower() == GAME_EXE and module_size == size:
                self.known = {f"{index}:{rva}": name for rva, name in rows}

    def stem(self, frame):
        return self.modules.get(frame.split(":")[0], ("", "?"))[1].lower().rsplit(".", 1)[0]

    def is_game(self, frame):
        return frame.partition(":")[0] in self.game

    def of(self, frame):
        if frame in self.known:
            return self.known[frame].lstrip("~")
        if frame in self.symbols:
            return self.symbols[frame].split("+")[0]
        stem = self.stem(frame)
        return frame.split(":")[1] if self.is_game(frame) else f"{stem}!{frame.split(':')[1]}"

    def stack(self, frames, depth):
        return " < ".join(self.of(f) for f in frames[:depth])

    def activity(self, weight, frames):
        """What a watched thread's sample shows: what it ran (cpu_profile's owner) or what it waited for: the first
        frame game_symbols.tsv names and the two callers above it, else the first three frames that are not the
        wait's own plumbing (a module's frames in a row count once)."""
        if weight >= 0.5:
            return "runs: " + owner_of(frames, self.modules, self.symbols)[0]
        leaf = self.symbols.get(frames[0], "") if frames else ""
        if leaf.startswith("NtGdiDdDDI"):
            return "in the graphics kernel: " + leaf.split("+")[0][len("NtGdiDdDDI") :]
        telling = [f for f in frames if not self.known.get(f, "").startswith("~") and self.stem(f) not in PLUMBING]
        named = next((k for k, f in enumerate(telling) if f in self.known), None)
        said: list[str] = []
        for frame in telling[named:] if named is not None else telling:
            stem = self.stem(frame)
            label = self.of(frame) if frame in self.known or self.is_game(frame) else stem
            if not said or said[-1] != label:
                said.append(label)
            if len(said) == 3:
                break
        return ("waits for a lock: " if "WaitForAlertByThreadId" in leaf else "waits: ") + " < ".join(said)


def table(title, slow, ordinary, slow_frames, ordinary_frames, top, floor=0.05):
    """`slow` and `ordinary`: name -> milliseconds in all; printed as milliseconds a frame, the largest growth first."""
    print(title)
    names = sorted(
        set(slow) | set(ordinary), key=lambda n: (-(slow[n] / slow_frames - ordinary[n] / ordinary_frames), n)
    )
    for name in names[:top]:
        a, b = slow[name] / slow_frames, ordinary[name] / ordinary_frames
        if max(a, b) >= floor:
            print(f"    {a:7.2f} ms a slow frame, {b:6.2f} an ordinary one ({a - b:+7.2f})  {name}")


def sample_indices(frame, times):
    """The present that ends a frame belongs to it alone. Keep indices so we can look up lock owners."""
    start, end, _ms = frame
    return range(bisect.bisect_right(times, start), bisect.bisect_right(times, end))


def under(frame, samples, times, marks):
    """One hit per sample, at the innermost occurrence, with the stack below it (leaf first)."""
    for i in sample_indices(frame, times):
        counter, tid, weight, stack = samples[i]
        if marks.isdisjoint(stack):
            continue
        at = next(k for k, f in enumerate(stack) if f in marks)
        yield counter, tid, weight, stack[:at]


def print_under(frame, matches, frequency, labels, rva, top):
    if not matches:
        print(f"    Under {rva}: no samples")
        return
    threads = {tid for _, tid, _, _ in matches}
    children = collections.Counter(labels.of(s[-1]) if s else "(the frame itself)" for _, _, _, s in matches)
    first, last = ((matches[i][0] - frame[0]) * 1000.0 / frequency for i in (0, -1))
    if len(matches) == 1:
        print(f"    Under {rva}: 1 sample at {first:.2f} ms")
    else:
        noun = "thread" if len(threads) == 1 else "threads"
        print(
            f"    Under {rva}: {len(matches)} samples on {len(threads)} {noun}, first/last at {first:.2f}/{last:.2f} ms"
        )
    for child, count in children.most_common(top):
        print(f"        {count:4d}x {child}")


def print_waits(frame, samples, times, frequency, watched, names, waits, labels, depth, shortest=1.5):
    """The watched threads' time lines inside one frame: runs of the same stack merged, lock owners under a wait."""
    indices = sample_indices(frame, times)
    for tid in sorted(watched, key=lambda t: names.get(t, t)):
        runs: list[list] = []  # [from ms, to ms, weight sum, samples, (stack, asleep), owner chains]
        for i in indices:
            counter, sample_tid, weight, stack = samples[i]
            if sample_tid != tid:
                continue
            at = (counter - frame[0]) * 1000.0 / frequency
            chain = []
            j = i
            while j in waits and len(chain) < 4:
                owner, lock = waits[j]
                text = f"lock {lock[-7:]} held by {names.get(owner, owner)}"
                # The owner's snapshot follows the waiter's within the tick.
                j = next(
                    (
                        k
                        for k in range(j + 1, min(j + 400, len(samples)))
                        if samples[k][1] == owner and samples[k][0] - counter < frequency * SAME_TICK
                    ),
                    -1,
                )
                if j >= 0:
                    text += f" [ran {samples[j][2]:.1f}: {labels.stack(samples[j][3], depth)}]"
                chain.append(text)
            key = (labels.stack(stack, depth), weight < 0.3)
            if runs and runs[-1][4] == key and at - runs[-1][1] < 6:
                runs[-1][1] = at
                runs[-1][2] += weight
                runs[-1][3] += 1
            else:
                runs.append([at, at, weight, 1, key, collections.Counter()])
            if chain:
                runs[-1][5][" -> ".join(chain)] += 1
        print(f"    -- {names.get(tid, tid)}:")
        for a, b, weight_sum, count, (stack_text, asleep), owners in runs:
            if b - a < shortest and not owners:
                continue
            state = "waits" if asleep else "     "
            print(f"       {a:6.1f}..{b:6.1f} ms  ran {weight_sum / count:4.2f}  {state} {stack_text[:300]}")
            for text, n in owners.most_common(3):
                print(f"              {n:3d}x {text[:420]}")


def budget(chosen, samples, times, period, watched, names, labels):
    """(thread name, activity) -> milliseconds a frame over the frames `chosen`, the watched threads only."""
    total: collections.Counter = collections.Counter()
    for frame in chosen:
        for i in sample_indices(frame, times):
            _counter, tid, weight, stack = samples[i]
            if tid in watched:
                total[(names.get(tid, tid), labels.activity(weight, stack))] += period
    return {key: ms / len(chosen) for key, ms in total.items()}


def main():  # noqa: C901
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("prefix")
    parser.add_argument("run_dir")
    parser.add_argument("--over", type=float, default=12.0, help="a slow frame: this many ms over the median (12)")
    parser.add_argument("--build", default="", help="a build of our add-on with its PDB, for its functions")
    parser.add_argument("--top", type=int, default=14, help="rows a table (14)")
    parser.add_argument("--threads", type=int, default=5, help="threads listed for one slow frame (5)")
    parser.add_argument("--frames", type=int, default=8, help="slow frames listed one by one (8)")
    parser.add_argument("--waits", action="store_true", help="the watched threads' time lines in each listed frame")
    parser.add_argument("--budget", action="store_true", help="the watched threads' ms a frame by activity")
    parser.add_argument("--depth", type=int, default=10, help="stack frames printed by --waits (10)")
    parser.add_argument("--game", default="", help="a thread's name: the game's own functions on it")
    parser.add_argument("--under", default="", help="a game frame's RVA (hex): what runs below it, on any thread")
    args = parser.parse_args()

    modules = load_modules(args.prefix)
    symbols = load_symbols(args.prefix)
    names, watched = load_threads(args.prefix)
    samples, hz = load_samples(args.prefix)
    period = 1000.0 / hz
    frames, step_of = load_presents(args.run_dir)
    if not frames:
        sys.exit("no frames of the route in presentmon.csv")
    median = statistics.median(f[2] for f in frames)
    covered = [f for f in frames if samples and samples[0][0] <= f[0] and f[1] <= samples[-1][0]]
    slow = [f for f in covered if f[2] - median >= args.over]
    ordinary = [f for f in covered if abs(f[2] - median) <= ORDINARY_MS]
    print(
        f"{len(frames)} frames in the route, median {median:.2f} ms; the sampling ({hz:.0f} Hz) covers {len(covered)}: "
        f"{len(slow)} slow ({args.over:.0f} ms or more over the median), {len(ordinary)} ordinary"
    )
    if not slow or not ordinary:
        return
    if (args.waits or args.budget) and not watched:
        sys.exit("--waits and --budget need a sampling made with cpu_sampler.exe --watch")
    labels = Labels(args.prefix, modules, symbols)
    marks = {f"{index}:{int(args.under, 16):x}" for index in labels.game} if args.under else set()
    times = [s[0] for s in samples]
    frequency = int(open(args.prefix + "_times.tsv", encoding="utf-8").readline().split(":")[1])
    waits = load_waits(args.prefix) if args.waits else {}

    own_index: set[str] = set()
    where = None
    if args.build:
        from cpu_tools import cpu_symbols

        wanted = os.path.basename(args.build).lower()
        sampled_path = ""
        for line in open(args.prefix + "_modules.tsv", encoding="utf-8").read().splitlines()[1:]:
            index, _base, _size, _system, path = line.split("\t", 4)
            if os.path.basename(path).lower() == wanted:
                own_index.add(index)
                sampled_path = path
        if not own_index:
            sys.exit(f"{wanted} is not among the sampled modules")
        built, image_size = cpu_symbols.sections(args.build)
        verdict = cpu_symbols.same_code(built, cpu_symbols.sections(sampled_path)[0])
        if verdict not in ("identical", "layout"):
            sys.exit(f"{args.build} is not the sampled build: {verdict}")
        where = cpu_symbols.Symbols(args.build, image_size).where

    def function_of(frame):
        return where(int(frame.split(":")[1], 16))[0] if where else "?"

    def collect(chosen):
        """Per frame of `chosen`: thread -> owner -> ms; and over all of them: owners, the add-on's entries, leaves."""
        per_frame = [collections.defaultdict(collections.Counter) for _ in chosen]
        owners, entries, inner = collections.Counter(), collections.Counter(), collections.Counter()
        for k, frame in enumerate(chosen):
            for i in sample_indices(frame, times):
                _counter, tid, weight, stack = samples[i]
                ms = weight * period
                owner, _frame = owner_of(stack, modules, symbols)
                per_frame[k][tid][owner] += ms
                owners[owner] += ms
                if own_index:
                    own = [f for f in stack if f.split(":")[0] in own_index]
                    if own:
                        entries[function_of(own[-1])] += ms
                        inner[function_of(own[0])] += ms
        return per_frame, owners, entries, inner

    slow_frames, slow_owners, slow_entries, slow_inner = collect(slow)
    ordinary_frames, ordinary_owners, ordinary_entries, ordinary_inner = collect(ordinary)
    usual = collections.defaultdict(collections.Counter)  # thread -> owner -> ms in all ordinary frames
    for frame in ordinary_frames:
        for tid, by_owner in frame.items():
            usual[tid].update(by_owner)

    for k in sorted(range(len(slow)), key=lambda i: -slow[i][2])[: args.frames]:
        print(f"A frame of {slow[k][2]:.1f} ms ({slow[k][2] - median:+.1f}), {step_of(slow[k][1])}:")
        threads = sorted(slow_frames[k].items(), key=lambda kv: -sum(kv[1].values()))
        for tid, by_owner in threads[: args.threads]:
            ran = sum(by_owner.values())
            ordinary_ran = sum(usual[tid].values()) / len(ordinary)
            parts = ", ".join(
                f"{owner} {ms:.1f} ({usual[tid][owner] / len(ordinary):.1f})"
                for owner, ms in sorted(by_owner.items(), key=lambda kv: -kv[1])
                if ms >= 0.5
            )
            print(f"    {names.get(tid, tid)[:26]:26s} ran {ran:5.1f} ms (ordinary {ordinary_ran:4.1f}): {parts}")
        if args.under:
            print_under(slow[k], list(under(slow[k], samples, times, marks)), frequency, labels, args.under, args.top)
        if args.waits:
            print_waits(slow[k], samples, times, frequency, watched, names, waits, labels, args.depth)

    table(
        f"All {len(slow)} slow frames against the {len(ordinary)} ordinary ones, the sampled threads together:",
        slow_owners,
        ordinary_owners,
        len(slow),
        len(ordinary),
        args.top,
    )
    if own_index:
        table(
            "The add-on's time by the callback it came in through:",
            slow_entries,
            ordinary_entries,
            len(slow),
            len(ordinary),
            args.top,
        )
        table(
            "The add-on's time by its innermost function:",
            slow_inner,
            ordinary_inner,
            len(slow),
            len(ordinary),
            args.top,
        )
    if args.game:
        game_tids = {tid for tid, name in names.items() if name == args.game}
        if not game_tids:
            sys.exit(f"no thread named {args.game!r} in {args.prefix}_threads.tsv")

        def game_functions(chosen):
            """The game's functions on the thread, inclusive: milliseconds over the frames of `chosen`."""
            inclusive = collections.Counter()
            for frame in chosen:
                for i in sample_indices(frame, times):
                    _counter, tid, weight, stack = samples[i]
                    if tid in game_tids:
                        for name in {labels.of(f) for f in stack if labels.is_game(f)}:
                            inclusive[name] += weight * period
            return inclusive

        table(
            f"The game's own functions on {args.game}, each wherever it is on a stack (a caller holds its callees):",
            game_functions(slow),
            game_functions(ordinary),
            len(slow),
            len(ordinary),
            args.top,
        )
    if args.under:

        def below(chosen):
            """Callees and threads over the frames of `chosen`, inclusive, in sampled CPU ms."""
            inclusive, threads = collections.Counter(), collections.Counter()
            for frame in chosen:
                for _counter, tid, weight, callees in under(frame, samples, times, marks):
                    threads[names.get(tid, tid)] += weight * period
                    for name in {labels.of(f) for f in callees} or {"(the frame itself)"}:
                        inclusive[name] += weight * period
            return inclusive, threads

        slow_below, slow_threads = below(slow)
        ordinary_below, ordinary_threads = below(ordinary)
        table(
            f"The threads with the game's frame {args.under} on their stacks:",
            slow_threads,
            ordinary_threads,
            len(slow),
            len(ordinary),
            args.top,
        )
        table(
            f"What runs below the game's frame {args.under}, each wherever it is below it (a caller holds its callees):",
            slow_below,
            ordinary_below,
            len(slow),
            len(ordinary),
            args.top,
        )
    if args.budget:
        in_slow = budget(slow, samples, times, period, watched, names, labels)
        in_ordinary = budget(ordinary, samples, times, period, watched, names, labels)
        print("The watched threads' milliseconds a frame by what they ran or waited for (slow, ordinary, growth):")
        for key in sorted(set(in_slow) | set(in_ordinary), key=lambda k: (k[0], -in_slow.get(k, 0.0), k[1])):
            a, b = in_slow.get(key, 0.0), in_ordinary.get(key, 0.0)
            if max(a, b) >= 0.25:
                print(f"    {key[0][:16]:16s} {a:6.2f} {b:6.2f} ({a - b:+6.2f})  {key[1]}")


if __name__ == "__main__":
    main()
