"""Arms of one scripted route compared, run by turns:

    route_ab.py OUT_DIR --arm NAME[:CHANGE+CHANGE...] [--arm ...] [--runs 3] [--first 1] [--route R] [--settle 45]
                        [--watch [cpu]] [--film FOLDER [--film-every 2] [--film-scale 2] [--film-crop X0,Y0,X1,Y1]]
                        [--no-monitor] [--dry-run]
    route_ab.py OUT_DIR --report [NAME...]
    route_ab.py OUT_DIR --restore

An arm is the installed build and ini with its changes, made before each of its runs and undone when the run ends,
whatever happens:
  ini=SECTION:KEY=VALUE  a key of the installed FF7RebirthMods.ini (added at its section's end, the section at the
                         file's end, when missing); the file is put back byte for byte
  off=PATH               a file or folder under the game's folder renamed to PATH.ab-off for the run; noscs and notex
                         are short for SCSKiller's recorder (End/Binaries/Win64/d3d12.dll) and our texture package's
                         folder (End/Content/Paks/~mods)
  fresh=PATH             a file the game or our add-on keeps under the game's folder, none for the run: renamed to
                         PATH.ab-off when it is there, and the file the run writes in its place deleted after it;
                         noanswers is short for our add-on's shader answers (common/dxc.hpp, KeepAnswers)
  plain                  our add-on's file renamed away and the game started as game.py start --plain does
  addon=FILE             another build of our add-on (a copy of its FF7RebirthMods.addon64, e.g. the installed one
                         kept before an install) in the installed one's place for the run, which waits beside it as
                         .ab-off: two builds compared by turns
  file=PATH@FILE         FILE in the place of the game's file PATH (under the game's folder) for the run, the game's
                         waiting beside it as .ab-off: e.g. another DLSS file
  put=PATH@FILE          FILE added as PATH (under the game's folder) for the run and deleted after it (a file there
                         waits beside it as .ab-off): e.g. where else the game's NGX looks for a library
  toggles=T              with --film: the capture step's toggles held for the route (route_session.py --toggles), such
                         as enabled=0 for the game's own lighting: the control of a film
A run is tools/game.py start --settle S, tools/route_session.py OUT_DIR/NAME-<i> --route R, tools/game.py close; the
runs go by turns (a-1 b-1 c-1 a-2 b-2 c-2 ...), 15 s apart. Refuses while the game runs (it may be the user's own
play). --restore undoes what a batch that was killed left changed (each run's folder records its changes while they stand).
--watch (not a timing run) adds the CPU sampler watching the game's main threads (build/cpu_sampler.exe --watch
-> OUT_DIR/NAME-<i>/cpu_*, read by cpu_hitches.py --waits) and a trace of Windows' graphics kernel (xperf ->
OUT_DIR/NAME-<i>/gpu.etl; it can hold personal data: keep it out of the repository and delete it afterwards);
--watch cpu the sampler alone (what the game's threads ran: no GPU times, no trace, a run's files some 100 MB).
--film FOLDER (not a timing run either: no table) films each run's route with the ray tracing's own capturer
(route_session.py --film: every --film-every-th present at 1/--film-scale size, of the box --film-crop of the
picture alone if given: a whole picture at half size every second present is some 6 GB a run, and after about 30
GB in a batch the drive fell behind and cut five films of twelve, 2026-12-10) into FOLDER/NAME-<i>.raw, the ini's
DumpFolder set for the run; RayTracing/tools/film.py, still_noise.py --during and tile_ratio.py read the films with
OUT_DIR/NAME-<i>/route.json. Each run starts the game afresh, so every film begins at the save's place. Each run's
folder keeps its arm's changes (arm.json) and our add-on's Loaded lines from the game's log (loaded.txt: the settings
the run had; the copy of the log it keeps begins at the route).

Why by turns, and three runs or more an arm: one arm's slow-frame totals spread 2-3x from run to run (2026-12-09: 10
to 155 ms of stalls a route on one build and ini), and what else the PC does drifts with the clock. Nothing else of
ours may run meanwhile (no build, no GPU test, no heavy disk work).

The table, per run and per arm (mean, least..most): the median frame; frames over it by 6..10 ms and by 10 ms or more
(count, the excess in ms) - stalls, compared in ms; frames of 1.35..2x and of 2x the median or more (count) - jitter,
compared as shares of the median, since a longer frame carries the same share as more milliseconds; the slowest
frame. Then each run's frames of 10 ms or more over its median: when in the route, how long, the GPU's busy time.
A timing batch needs a monitor on (PresentMon sees no present without one): without one it refuses to start unless
--no-monitor (2026-12-10: the fourth batch in four days timed with nobody at the PC and the monitor off), and a run
that began without one says so. A run PresentMon recorded nothing of (no monitor on: perf_session.monitor_on) is
listed by the ray tracing's own "Frame
spikes" log lines instead: its presents from up to ten seconds before the route to its end, their mean, those later
than 1.6x the median of the 31 before them and 3 ms more, their time over those medians, the slowest.
"""

import argparse
import filecmp
import hashlib
import json
import os
import statistics
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frame_spikes
from installed_ini import RAY_TRACING, set_key
from perf_session import GAME, GAME_DIR, game_running, monitor_on
from route_session import load_frames, parse_route
from session_files import copy_file, write_bytes

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
GAME_ROOT = os.path.normpath(os.path.join(GAME_DIR, "..", "..", ".."))
INI = os.path.join(GAME_DIR, "FF7RebirthMods.ini")
ADDON = "End/Binaries/Win64/FF7RebirthMods.addon64"
SHORT = {
    "noscs": "off=End/Binaries/Win64/d3d12.dll",
    "notex": "off=End/Content/Paks/~mods",
    "noanswers": "fresh=End/Binaries/Win64/FF7RebirthMods/cache/shader-answers.bin",
}
OFF = ".ab-off"
ROUTE = "wait:2,:1.4@26,wait:5,w:3.0,w:3.0@13,wait:3,w:3.0,w:3.0@13,w:3.0,w:3.0@13,w:3.0,w:3.0@13,wait:2"
XPERF = "C:/Program Files (x86)/Windows Kits/10/Windows Performance Toolkit/xperf.exe"
SAMPLER = os.path.join(REPO, "build", "cpu_sampler.exe")
TRACE = "FF7RouteAb"
RECORD = "changes.json"
STALL_MS = 10.0


def now():
    return time.strftime("%H:%M:%S")


def unmangled(path):
    """An arm's path as given, where Git Bash's argument conversion mangled it: an argument with two ':' (an arm with
    an ini change) is converted as a list of paths, so /c/Users/... comes as C:\\c\\Users\\... (2026-12-12)."""
    drive, rest = os.path.splitdrive(path)
    parts = rest.replace("\\", "/").split("/")
    if drive and not os.path.exists(path) and len(parts) > 2 and len(parts[1]) == 1 and parts[1].isalpha():
        given = os.path.normpath(parts[1] + ":/" + "/".join(parts[2:]))
        if os.path.exists(given):
            print(f"(Git Bash's conversion undone: {path} is {given})", flush=True)
            return given
    # A C:/... path after another ':' in the argument (file=PATH@C:/...): the list split at the drive's ':', its
    # rest taken as under Git's own folder, joined with ';': ...@C;C:\Program Files\Git\Users\... (2026-12-12).
    head, sep, tail = path.rpartition(";")
    git = "\\Program Files\\Git\\"
    if sep and head[-1:].isalpha() and git in tail and not os.path.exists(path):
        given = os.path.normpath(head[-1] + ":\\" + tail.split(git, 1)[1])
        if os.path.exists(given):
            print(f"(Git Bash's conversion undone: {path} is {given})", flush=True)
            return given
    return path


def parse_arm(spec):
    """NAME[:CHANGE+CHANGE...] -> (name, changes), each change ("ini", section, key, value), ("off", path),
    ("fresh", path), ("put", path, file), ("swap", path, file) or ("plain",)."""
    name, _, rest = spec.partition(":")
    if not name.replace("_", "").isalnum():
        sys.exit(f"an arm's name is letters, digits and _: {name!r}")
    changes = []
    for change in filter(None, rest.split("+")):
        change = SHORT.get(change, change)
        if change == "plain":
            changes += [("plain",), ("off", ADDON)]
        elif change.startswith("off="):
            changes.append(("off", change[4:]))
        elif change.startswith("fresh="):
            changes.append(("fresh", change[6:]))
        elif change.startswith("put=") and "@" in change:
            path, source = change[4:].split("@", 1)
            changes.append(("put", path, unmangled(os.path.abspath(source))))
        elif change.startswith("file=") and "@" in change:
            path, source = change[5:].split("@", 1)
            changes.append(("swap", path, unmangled(os.path.abspath(source))))
        elif change.startswith("addon="):
            changes.append(("swap", ADDON, unmangled(os.path.abspath(change[6:]))))
        elif change.startswith("toggles=") and change[8:]:
            changes.append(("toggles", change[8:]))
        elif change.startswith("ini=") and ":" in change and "=" in change.split(":", 1)[1]:
            section, rest_of = change[4:].split(":", 1)
            key, value = rest_of.split("=", 1)
            changes.append(("ini", section, key, value))
        else:
            sys.exit(
                f"arm {name}: not a change: {change!r} (ini=SECTION:KEY=VALUE, off=PATH, fresh=PATH, noscs, notex, "
                "noanswers, plain, addon=FILE, file=PATH@FILE, put=PATH@FILE, toggles=T)"
            )
    return name, changes


def set_ini(section, key, value):
    set_key(INI, section, key, value, create_section=True)


def digest(path):
    with open(path, "rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


class Changes:
    """An arm's changes for one run: made by apply(), undone by undo() (also after a failure halfway)."""

    def __init__(self, changes, run_dir):
        self.changes = changes
        self.ini_copy = os.path.join(run_dir, "FF7RebirthMods.ini.before")
        self.record = os.path.join(run_dir, RECORD)  # the renames that stand, for --restore after a killed batch
        # Paths renamed to .ab-off; of those, the ones a file took the place of, by that file's SHA-256 (its source may
        # be built anew before the run ends).
        self.renamed, self.swapped = [], {}
        self.fresh = []  # paths whose file the run writes is deleted when it ends (fresh=PATH)
        if os.path.exists(self.record):
            with open(self.record, encoding="utf-8") as stream:
                kept = json.load(stream)
            if isinstance(kept, list):
                self.renamed = kept
            else:
                self.renamed, self.swapped, self.fresh = kept["renamed"], kept["swapped"], kept.get("fresh", [])

    def save_record(self):
        record = {"renamed": self.renamed, "swapped": self.swapped, "fresh": self.fresh}
        write_bytes(self.record, json.dumps(record).encode("utf-8"))

    def rename_away(self, path, swapped_for=None, *, fresh=False):
        if os.path.exists(path + OFF):
            raise RuntimeError(f"{path}{OFF} is there already: route_ab.py OUT_DIR --restore undoes a killed batch")
        exists = os.path.exists(path)
        if not exists and not fresh:
            raise FileNotFoundError(path)
        if swapped_for:
            self.swapped[path] = digest(swapped_for)
        if exists:
            self.renamed.append(path)
        if fresh:
            self.fresh.append(path)
        # Journal both flags together. Recovery uses the presence of OFF to
        # distinguish a completed rename from one interrupted before it ran.
        self.save_record()
        if exists:
            os.rename(path, path + OFF)

    def apply(self):
        for change in self.changes:
            if change[0] == "ini":
                if not os.path.exists(self.ini_copy):
                    copy_file(INI, self.ini_copy)
                set_ini(*change[1:])
            elif change[0] == "off":
                path = os.path.join(GAME_ROOT, change[1])
                if not os.path.exists(path):
                    raise RuntimeError(f"{path} is not there to switch off")
                self.rename_away(path)
            elif change[0] == "fresh":
                self.rename_away(os.path.join(GAME_ROOT, change[1]), fresh=True)
            elif change[0] == "put":
                path, source = os.path.join(GAME_ROOT, change[1]), change[2]
                if not os.path.isfile(source):
                    raise RuntimeError(f"{source} is not there to put in")
                self.rename_away(path, source, fresh=True)
                copy_file(source, path)
            elif change[0] == "swap":
                path, source = os.path.join(GAME_ROOT, change[1]), change[2]
                if not (os.path.isfile(path) and os.path.isfile(source)):
                    raise RuntimeError(f"{path} and {source} are not both there to swap")
                self.rename_away(path, source)
                copy_file(source, path)

    def undo(self):
        """Everything put back; what there is to say about it."""
        said = []
        for path in self.fresh:
            if path in self.renamed and not os.path.exists(path + OFF):
                continue  # original never moved or already restored
            if path in self.swapped and os.path.isfile(path) and digest(path) != self.swapped[path]:
                if path not in self.renamed:
                    said.append(f"{path} was changed by another writer and left in place")
                continue
            if os.path.isfile(path):
                os.remove(path)  # the run's own
        self.fresh = []
        conflicts = []
        for path in reversed(self.renamed):
            if not os.path.exists(path + OFF):
                continue  # recorded, and the rename never happened
            if path in self.swapped and os.path.isfile(path) and digest(path) == self.swapped[path]:
                os.remove(path)  # the file that took its place for the run
            if not os.path.exists(path):
                os.rename(path + OFF, path)
            elif os.path.isfile(path) and filecmp.cmp(path, path + OFF, shallow=False):
                # SCSKiller's app puts its recorder back by itself once the game has closed.
                os.remove(path + OFF)
                said.append(f"{os.path.basename(path)} was already back (the same bytes)")
            else:
                conflicts.append(path)
                said.append(f"BOTH {path} AND ITS {OFF} COPY EXIST AND DIFFER: left as they are")
        self.renamed = list(reversed(conflicts))
        self.swapped = {path: self.swapped[path] for path in conflicts if path in self.swapped}
        if conflicts:
            self.save_record()
        elif os.path.exists(self.record):
            os.remove(self.record)
        if os.path.exists(self.ini_copy):
            copy_file(self.ini_copy, INI)
            if filecmp.cmp(self.ini_copy, INI, shallow=False):
                os.remove(self.ini_copy)
            else:
                said.append(f"THE INI WAS NOT PUT BACK: {self.ini_copy}")
        return said


def tool(script, *args, log):
    """One of the session tools, its output into `log`; its exit code."""
    with open(log, "w", encoding="utf-8") as out:
        return subprocess.run([sys.executable, os.path.join(TOOLS, script), *args], stdout=out, stderr=out).returncode


def last_line(path):
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines() if os.path.exists(path) else []
    return lines[-1][:160] if lines else ""


def keep_loaded_lines(run_dir):
    """Our add-on's Loaded lines from the game's whole log (the settings the run had) into the run's loaded.txt."""
    log = os.path.join(GAME_DIR, "ReShade.log")
    if os.path.exists(log):
        lines = open(log, encoding="utf-8", errors="replace").read().splitlines()
        kept = [line for line in lines if "[FF7 Rebirth Mods]" in line and " Loaded" in line]
        open(os.path.join(run_dir, "loaded.txt"), "w", encoding="utf-8").write("".join(k + "\n" for k in kept))


def run_once(name, changes, run_dir, args):
    """Only a complete route followed by a clean shutdown and restoration counts."""
    folder = Path(run_dir)
    folder.mkdir(parents=True, exist_ok=True)
    made = Changes(changes, run_dir)
    if made.renamed or made.fresh or Path(made.ini_copy).exists():
        raise RuntimeError(f"{folder} has pending changes. Restore the previous run first.")
    arm = {"arm": name, "changes": [list(c) for c in changes], "complete": False}
    write_bytes(folder / "arm.json", json.dumps(arm).encode())
    route = None
    sampler = None
    try:
        made.apply()
        # Without the ray tracing (plain, or its part left out) no line of its says the device or the world came.
        rt_out = ("plain",) in changes or ("ini", RAY_TRACING, "Load", "0") in changes
        plain = ["--plain"] if rt_out else []
        code = tool("game.py", "start", *plain, "--settle", str(args.settle), log=os.path.join(run_dir, "start.log"))
        print(f"  start exit {code}: {last_line(os.path.join(run_dir, 'start.log'))}", flush=True)
        if code == 0:
            if args.watch == "all":
                subprocess.run(
                    [XPERF, "-start", TRACE, "-on", "Microsoft-Windows-DxgKrnl:0x50000000083080C3:5", "-f",
                     os.path.join(run_dir, "gpu.etl"), "-BufferSize", "1024", "-MinBuffers", "128", "-MaxBuffers", "512"],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )  # fmt: skip
            if args.watch:
                seconds = sum(float(step.get("seconds", 0.0)) for step in parse_route(args.route)) + 10
                sampler = subprocess.Popen(
                    [SAMPLER, GAME, f"{seconds:.0f}", os.path.join(run_dir, "cpu"), "--hz", "500", "--threads", "200",
                     "--stack", "32", "--watch", "RHIThread,RenderThread,#0"],
                    stdout=open(os.path.join(run_dir, "sampler.log"), "w"), stderr=subprocess.STDOUT,
                )  # fmt: skip
            film = []
            if args.film:
                film = ["--film", os.path.basename(run_dir), "--every", str(args.film_every)]
                film += ["--scale", str(args.film_scale)] + (["--crop", args.film_crop] if args.film_crop else [])
                for change in changes:
                    if change[0] == "toggles":
                        film += ["--toggles", change[1]]
            route_log = os.path.join(run_dir, "route.log")
            route = tool("route_session.py", run_dir, "--route", args.route, *film, log=route_log)
            print(f"  route exit {route}", flush=True)
            for line in open(route_log, encoding="utf-8", errors="replace").read().splitlines() if args.film else []:
                if " film " in line or "Frames judged" in line or "not in front" in line:
                    print("  " + line[:300], flush=True)
            if args.watch == "all":
                subprocess.run([XPERF, "-stop", TRACE], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            if args.watch and sampler is not None:
                sampler.wait(timeout=600)
        closed = tool("game.py", "close", "--force", log=os.path.join(run_dir, "close.log")) if game_running() else 0
        print(f"  close exit {closed}: {last_line(os.path.join(run_dir, 'close.log'))}", flush=True)
        if not game_running():
            keep_loaded_lines(run_dir)
        arm.update(start_exit=code, route_exit=route, close_exit=closed)
    finally:
        if args.watch == "all":
            subprocess.run([XPERF, "-stop", TRACE], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        running = game_running()
        if running:
            print("  GAME STILL RUNNING. Close it and run route_ab.py OUT_DIR --restore.", flush=True)
        else:
            for line in made.undo():
                print("  " + line, flush=True)
    restored = not running and not made.renamed and not Path(made.ini_copy).exists()
    complete = code == route == closed == 0 and restored and usable_route(folder)
    arm.update(complete=complete, restored=restored)
    write_bytes(folder / "arm.json", json.dumps(arm).encode())
    return complete


def usable_route(folder):
    """A partial route is written even when recording was interrupted or focus was lost."""
    try:
        route = json.loads((folder / "route.json").read_bytes())
        if not route["steps"] or not isinstance(route["qpc_frequency"], int) or route["qpc_frequency"] <= 0:
            return False
        previous = 0
        for step in route["steps"]:
            start, end = step["qpc"]
            if not isinstance(start, int) or not isinstance(end, int) or not previous <= start < end:
                return False
            if step.get("behind_seconds", 0) != 0:
                return False
            previous = end
        return True
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        return False


def finished_run(folder):
    if not usable_route(folder):
        return False
    try:
        arm = json.loads((folder / "arm.json").read_bytes())
    except FileNotFoundError:
        return True  # standalone historical recordings
    except (OSError, ValueError):
        return False
    # Historical arms lack exit codes. Reject recorded focus loss even for those.
    return isinstance(arm, dict) and arm.get("complete", True) is True


def restore(out_dir):
    """What the runs in OUT_DIR left changed, put back (after a batch that was killed)."""
    if game_running():
        sys.exit("the game runs: nothing done")
    found = 0
    for entry in sorted(os.listdir(out_dir)):
        run_dir = os.path.join(out_dir, entry)
        made = Changes([], run_dir) if os.path.isdir(run_dir) else None
        if made is None or not (made.renamed or made.fresh or os.path.exists(made.ini_copy)):
            continue
        found += 1
        print(f"{entry}: put back" + "".join("; " + line for line in made.undo()))
    print(f"{found} runs had changes standing")


def route_frames(run_dir):
    """The route's frames (route_session.load_frames; none where PresentMon wrote no file) with the route's start
    (ticks) and the counter's frequency."""
    route = json.load(open(os.path.join(run_dir, "route.json"), encoding="utf-8"))
    first, last = route["steps"][0]["qpc"][0], route["steps"][-1]["qpc"][1]
    path = os.path.join(run_dir, "presentmon.csv")
    frames = [f for f in load_frames(path) if first <= f[0] < last] if os.path.exists(path) else []
    return frames, first, route["qpc_frequency"]


LOG_COLUMNS = (("presents", "{:8.0f}"), ("mean", "{:7.2f}"), ("late", "{:5.1f}"), ("late ms", "{:7.0f}"),
               ("slowest", "{:8.1f}"))  # fmt: skip
LOG_HEAD = "            presents    mean   late: n  ms over   slowest"


def log_measures(run_dir):
    """A run by the ray tracing's "Frame spikes" lines in its copy of the log (None without one)."""
    path = os.path.join(run_dir, "reshade.log")
    if not os.path.exists(path):
        return None
    windows = frame_spikes.windows(open(path, encoding="utf-8", errors="replace").read())
    presents = sum(w["presents"] for w in windows)
    if presents == 0:
        return None
    return {
        "presents": presents,
        "mean": sum(w["mean"] * w["presents"] for w in windows) / presents,
        "late": sum(w["late"] for w in windows),
        "late ms": sum(w["late ms"] for w in windows),
        "slowest": max(w["slowest"] for w in windows),
    }


def log_row(label, m):
    return f"{label:11s} " + "  ".join(fmt.format(m[key]) for key, fmt in LOG_COLUMNS)


def measures(frames):
    """median; count and excess ms of frames 6..10 and 10+ ms over it; counts at 1.35..2x and 2x+; the slowest."""
    times = [f[1] for f in frames]
    median = statistics.median(times)
    small = [t - median for t in times if 6.0 <= t - median < STALL_MS]
    stalls = [t - median for t in times if t - median >= STALL_MS]
    return {
        "median": median,
        "small": len(small),
        "small ms": sum(small),
        "stalls": len(stalls),
        "stall ms": sum(stalls),
        "1.35x": sum(1.35 <= t / median < 2.0 for t in times),
        "2x": sum(t / median >= 2.0 for t in times),
        "slowest": max(times),
    }


COLUMNS = (("median", "{:6.2f}"), ("small", "{:3.0f}"), ("small ms", "{:5.0f}"), ("stalls", "{:3.0f}"),
           ("stall ms", "{:5.0f}"), ("1.35x", "{:3.0f}"), ("2x", "{:3.0f}"), ("slowest", "{:6.1f}"))  # fmt: skip
HEAD = "            median   6..10 ms: n   ms     10+ ms: n    ms   1.35..2x   2x+   slowest"


def row(label, m):
    v = [fmt.format(m[key]) for key, fmt in COLUMNS]
    return f"{label:11s} {v[0]}       {v[1]} {v[2]}          {v[3]} {v[4]}     {v[5]}     {v[6]}   {v[7]}"


def report(out_dir, names):
    """The table of every run of the arms found in OUT_DIR (NAME-<i> folders), and each run's stalls."""
    runs = {}
    for entry in sorted(os.listdir(out_dir)):
        stem, _, number = entry.rpartition("-")
        if not stem or not number.isdigit() or (names and stem not in names):
            continue
        run_dir = os.path.join(out_dir, entry)
        if finished_run(Path(run_dir)):
            runs.setdefault(stem, []).append((int(number), run_dir))
    if not runs:
        print("no finished runs")
        return
    listed = []
    by_log = {}  # the runs PresentMon recorded nothing of, by the add-on's own lines
    for name in names or sorted(runs):
        of_arm = []
        for number, run_dir in sorted(runs.get(name, [])):
            frames, first, frequency = route_frames(run_dir)
            if len(frames) < 100:
                m = log_measures(run_dir)
                if m is None:
                    print(f"{name}-{number}: {len(frames)} frames (too few)")
                else:
                    by_log.setdefault(name, []).append((number, m))
                continue
            m = measures(frames)
            of_arm.append(m)
            if not listed:
                print(HEAD)
            print(row(f"{name}-{number}", m))
            listed.append((f"{name}-{number}", m["median"], frames, first, frequency))
        if len(of_arm) > 1:
            mean = {key: statistics.mean(m[key] for m in of_arm) for key, _ in COLUMNS}
            print(row(f"{name} mean", mean))
            print(
                f"{name + ' range':11s} "
                + "; ".join(
                    f"{key} {min(m[key] for m in of_arm):.0f}..{max(m[key] for m in of_arm):.0f}"
                    for key in ("small ms", "stall ms", "slowest")
                )
            )
    if by_log:
        print(
            ("\n" if listed else "")
            + "PresentMon recorded nothing of these runs (no monitor on?): by the ray tracing's own Frame spikes lines, "
            "from up to 10 s before the route to its end\n" + LOG_HEAD
        )
        for name, of_arm in by_log.items():
            for number, m in of_arm:
                print(log_row(f"{name}-{number}", m))
            if len(of_arm) > 1:
                print(log_row(f"{name} mean", {k: statistics.mean(m[k] for _, m in of_arm) for k, _ in LOG_COLUMNS}))
                print(
                    f"{name + ' range':11s} "
                    + "; ".join(
                        f"{key} {min(m[key] for _, m in of_arm):.{digits}f}..{max(m[key] for _, m in of_arm):.{digits}f}"
                        for key, digits in (("mean", 2), ("late ms", 0), ("slowest", 1))
                    )
                )
    if not listed:
        return
    print(f"\nFrames {STALL_MS:.0f} ms or more over the median (s into the route: frame ms, GPU busy ms):")
    for label, median, frames, first, frequency in listed:
        stalls = [f for f in frames if f[1] - median >= STALL_MS]
        print(
            f"  {label:10s} "
            + ("  ".join(f"{(f[0] - first) / frequency:.1f}: {f[1]:.0f}, {f[2]:.0f}" for f in stalls) or "none")
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out_dir")
    parser.add_argument("names", nargs="*", help="with --report: only these arms")
    parser.add_argument("--arm", action="append", default=[], help="NAME[:CHANGE+CHANGE...]")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--first", type=int, default=1, help="the first run's number (to add runs to a batch)")
    parser.add_argument("--route", default=ROUTE)
    parser.add_argument("--settle", type=float, default=45.0)
    parser.add_argument(
        "--watch",
        nargs="?",
        const="all",
        choices=["all", "cpu"],
        help="the CPU sampler and xperf's trace (cpu: the sampler)",
    )
    parser.add_argument("--film", default="", metavar="FOLDER", help="film each run's route into FOLDER/NAME-<i>.raw")
    parser.add_argument("--film-every", type=int, default=2, help="with --film: every N-th present (default 2)")
    parser.add_argument("--film-scale", type=int, default=2, help="with --film: 1/N size (default 2)")
    parser.add_argument("--film-crop", default="", metavar="X0,Y0,X1,Y1", help="with --film: that box of the picture")
    parser.add_argument("--report", action="store_true")
    parser.add_argument("--restore", action="store_true", help="undo what a killed batch left changed")
    parser.add_argument("--dry-run", action="store_true", help="check the arms and print the plan")
    parser.add_argument(
        "--no-monitor", action="store_true", help="time the runs by the add-on's own lines when no monitor is on"
    )
    args = parser.parse_args()
    args.out_dir = os.path.abspath(args.out_dir)
    if args.report:
        report(args.out_dir, args.names)
        return
    if args.restore:
        restore(args.out_dir)
        return
    arms = [parse_arm(spec) for spec in args.arm]
    if not arms:
        sys.exit("no --arm")
    if args.film:
        # The capturer writes where the ini's DumpFolder says: set for the run like any other change of an arm (the
        # ini, with the CaptureSequence route_session.py writes into it, is put back byte for byte after the run).
        folder = os.path.abspath(args.film).replace(os.sep, "/")
        arms = [(name, [("ini", RAY_TRACING, "DumpFolder", folder), *changes]) for name, changes in arms]
    for name, changes in arms:
        if not args.film and any(change[0] == "toggles" for change in changes):
            sys.exit(f"arm {name}: toggles=T is for a film (--film FOLDER)")
        for change in changes:
            if change[0] in ("off", "swap") and not os.path.exists(os.path.join(GAME_ROOT, change[1])):
                sys.exit(f"arm {name}: {os.path.join(GAME_ROOT, change[1])} is not there")
            if change[0] == "swap" and not os.path.isfile(change[2]):
                sys.exit(f"arm {name}: {change[2]} is not there")
    if args.watch and not (os.path.exists(SAMPLER) and (args.watch == "cpu" or os.path.exists(XPERF))):
        sys.exit(f"--watch needs {SAMPLER} (build.ps1 cpu_sampler)" + (f" and {XPERF}" if args.watch == "all" else ""))
    plan = [(name, changes, k) for k in range(args.first, args.first + args.runs) for name, changes in arms]
    minutes = len(plan) * {"all": 6, "cpu": 4}.get(args.watch, 3)  # (--watch: xperf and the sampler's files)
    print(f"{len(plan)} runs, about {minutes} minutes: " + " ".join(f"{name}-{k}" for name, _, k in plan))
    if args.dry_run:
        for name, changes in arms:
            print(f"  {name}: {changes or 'as installed'}")
        return
    if game_running():
        sys.exit("the game runs: nothing done")
    os.makedirs(args.out_dir, exist_ok=True)
    if args.film:
        os.makedirs(args.film, exist_ok=True)
    if not args.film and not args.no_monitor and not monitor_on():
        sys.exit("no monitor is on: PresentMon would record nothing (switch one on, or --no-monitor): nothing done")
    for i, (name, changes, k) in enumerate(plan):
        print(f"== {name}-{k} {now()}" + ("" if monitor_on() else " (no monitor on)"), flush=True)
        if not run_once(name, changes, os.path.join(args.out_dir, f"{name}-{k}"), args):
            sys.exit(f"stopped at {name}-{k}")
        if i + 1 < len(plan):
            time.sleep(15)
    print(f"batch done {now()}\n")
    if args.film:
        print(f"films in {os.path.abspath(args.film)} (not timing runs: no table)")
    else:
        report(args.out_dir, [name for name, _ in arms])


if __name__ == "__main__":
    main()
