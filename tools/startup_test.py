"""Starts of the game, one after another, for a fault of its first seconds (StreamingFix/docs/recon.md, "The crash at
the start"): startup_test.py OUT_DIR ARM... [--runs N] [--hold MS ALL_MS QUEUES] [--seconds 30]

An arm is NAME[:CHANGE+CHANGE...] with route_ab.py's changes (ini=SECTION:KEY=VALUE, addon=FILE, plain). Each run puts
the queue race add-on in (tools/native/queue_race.cpp, `build.ps1 FF7RebirthQueueRace`; --hold 0 0 1, the default, only watches),
starts the game to its title, waits until it has run --seconds (or has stood still for 6 s: "stuck"), closes it and puts everything back: add-on, ini, saves.
Runs go by turns. OUT_DIR/<arm>-<i>.txt is the add-on's own record, OUT_DIR/runs.csv has a line a run. Crash reports the
runs made are moved into OUT_DIR (they hold personal data: keep them out of the repository). Refuses while the game runs.
"""

import argparse
import csv
import glob
import os
import re
import shutil
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game
import route_ab

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROBE = os.path.join(ROOT, "build", "FF7RebirthQueueRace.addon64")
BESIDE = os.path.dirname(route_ab.ADDON)


def crash_folders():
    return {
        folder
        for saves in game.SAVE_FOLDERS
        for folder in glob.glob(os.path.join(glob.escape(os.path.dirname(saves)), "Saved", "Crashes", "UE4CC-*"))
    }


def end_reporter(before):
    """Unreal's crash dialog of a run's own crash (the ones there before it are not ours to end)."""
    for pid in reporters() - before:
        subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)


def reporters():
    out = subprocess.run(
        ["tasklist", "/FI", "IMAGENAME eq CrashReportClient.exe", "/NH", "/FO", "CSV"], capture_output=True, text=True
    ).stdout
    return {int(line.split('","')[1]) for line in out.splitlines() if line.startswith('"')}


def run(name, changes, args):
    folder = os.path.join(args.out, name)
    os.makedirs(folder)
    record, settings = os.path.abspath(folder + ".txt"), os.path.join(folder, "queue_race.txt")
    with open(settings, "w", encoding="ascii") as out:
        out.write(f"{args.hold[0]:g} {args.hold[1]:g} {args.hold[2]:g}\n{record}\n")
    probe = [
        ("put", os.path.join(BESIDE, os.path.basename(PROBE)), PROBE),
        ("put", os.path.join(BESIDE, "queue_race.txt"), settings),
    ]
    made = route_ab.Changes([*changes, *probe], folder)
    crashes, dialogs = crash_folders(), reporters()
    plain = any(change[0] == "off" for change in changes)
    began, lived, crash = time.time(), 0.0, None
    try:
        made.apply()
        start = [sys.executable, os.path.join(ROOT, "tools", "game.py"), "start", "--title", "--plain"]
        started = subprocess.run(start, capture_output=True, text=True)
        process = game.session_process()
        while game.game_running() and time.time() - process_start(process, began) < args.seconds:
            time.sleep(0.5)
            if crash_folders() - crashes:
                break
            if stood_still(record):
                crash = "stuck"
                break
        lived = time.time() - process_start(process, began)
        if crash_folders() - crashes:
            time.sleep(4.0)  # the report written
            process = process or tuple(game.read_marker().get("games", [[0, began]])[-1])
            crash = game.engine_crash(process) or "a crash"
            end_reporter(dialogs)
        with open(os.path.join(folder, "start.txt"), "w", encoding="utf-8") as out:
            out.write(started.stdout + started.stderr)
        if os.path.exists(game.LOG):
            shutil.copyfile(game.LOG, os.path.join(folder, "ReShade.log"))
    finally:
        if crash == "stuck":
            game.force_close(process)  # (with a dump of its threads)
        for _ in range(3):
            subprocess.run(
                [sys.executable, os.path.join(ROOT, "tools", "game.py"), "close", "--put-back", "--force"],
                capture_output=True,
                text=True,
            )
            if not game.game_running():
                break
            time.sleep(5.0)
        if game.game_running():
            raise RuntimeError("the game still runs, the run's changes stand (route_ab.py --restore)")
        said = made.undo()
    text = open(record, encoding="utf-8", errors="replace").read() if os.path.exists(record) else ""
    overruns = len(re.findall(r"^OVERRUN", text, re.M))
    inside = len(re.findall(r"^joined inside", text, re.M))
    row = {
        "run": name,
        "plain": int(plain),
        "seconds": round(lived, 1),
        "queues": max([int(n) for n in re.findall(r"-> (\d+), room", text)], default=0),
        "overruns": overruns,
        "joined_with_room": inside,
        "crash": crash or "",
        "said": " ".join(said),
    }
    print(time.strftime("%H:%M:%S"), row, flush=True)
    return row, crash_folders() - crashes


def stood_still(record):
    """True when the game had begun to submit work and has submitted none for six of the record's seconds."""
    try:
        walks = [int(n) for n in re.findall(r"^alive at \d+ ms: (\d+) walks", open(record).read(), re.M)]
    except OSError:
        return False
    return len(walks) > 6 and walks[-1] > 0 and walks[-1] == walks[-7]


def process_start(process, fallback):
    return process[1] if process else fallback


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out")
    parser.add_argument("arms", nargs="+")
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--hold", type=float, nargs=3, default=[0.0, 0.0, 1.0])
    parser.add_argument("--seconds", type=float, default=30.0)
    args = parser.parse_args()
    if game.game_running():
        sys.exit("the game runs: nothing started")
    if not os.path.isfile(PROBE):
        sys.exit(f"{PROBE} is not built")
    args.out = os.path.abspath(args.out)
    arms = [route_ab.parse_arm(arm) for arm in args.arms]
    os.makedirs(args.out, exist_ok=True)
    rows, reports = [], set()
    try:
        for i in range(1, args.runs + 1):
            for name, changes in arms:
                row, made = run(f"{name}-{i}", changes, args)
                rows.append(row)
                reports |= made
    finally:
        if rows:
            with open(os.path.join(args.out, "runs.csv"), "w", newline="", encoding="utf-8") as out:
                table = csv.DictWriter(out, list(rows[0]))
                table.writeheader()
                table.writerows(rows)
        for report in reports:
            shutil.move(report, os.path.join(args.out, os.path.basename(report)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
