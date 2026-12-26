"""The same moments of the game under each lighting, filmed at the screen's own rate for comparison videos and pictures
(shared analysis Python).

tools/compare_film.py record FOLDER MODE flight|CHAPTER [--seconds S] [--gain 1] [--unfilmed] [--ini KEY=VALUE ...]
tools/compare_film.py fps FOLDER [FROM TO] [--check]

record  one session: the Chapter 12 flight (its save opens on it) or the opening of CHAPTER through Chapter Selection,
        in MODE: `original` (every part of the add-on off: the game without us, RenoDX's HDR as in all of them; it
        holds itself to 120 frames a second), `uncapped` (the same with our Frame Limit alone, to time it), `fixes`
        (our other parts, the ray tracing's not loaded), `game` (all of them, the lighting switched off, and so Ray
        Reconstruction too), `default` (shadows and AO), `rt`, `pt`, and the last three with `-quality`. Writes FOLDER/film.mkv (4K, 60 pictures a second, HDR mapped to SDR as noise_session.to_sdr does,
        build/screen_film.exe), film.csv (each picture's time) and presents.csv (PresentMon, the same seconds: the
        frame rates of the film itself). --gain times the light before that mapping, the same for every mode of a
        scene. Half a GB for three minutes: delete them once the videos are made. --unfilmed only times it: the
        film costs the game a little speed, so the figures to quote come from here. --ini: ray tracing settings of
        the session's own, what they dump in FOLDER (LampLog=3 for lamps_replay).
fps     frames a second between two seconds of the film (all of it without them): mean, median, the slowest 1%, and
        how long the graphics card and the processor worked on a frame. --check requires a complete FROM TO segment
        of independent flips, as used by tools/time_arms.sh.
"""

import argparse
import csv
import os
import subprocess
import sys
import time
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import _winapi
import msvcrt

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
import bench_lighting
import cabin_sweep
import chapter_tour
import check_cabin
import check_place
import drive
import game
import noise_session
import perf_session as perf

ROOT = check_cabin.ROOT
PARTS = (
    "Anisotropic",
    "FrameLimit",
    "NpcMotion",
    "FF7RebirthRayTracing",
    "StreamingFix",
    "VegetationAndHairFix",
)
MODES = ("original", "uncapped", "fixes", "game", "default", "rt", "pt")
SIZE = "3840x2160"
RATE = 60


def settings_of(mode):
    base, _, quality = mode.partition("-")
    if base not in MODES or quality not in ("", "quality"):
        raise ValueError(f"No mode {mode}")
    if base == "fixes":
        return {"FF7RebirthRayTracing/Load": "0"}
    if base in ("original", "uncapped"):
        return {f"{part}/Load": "0" for part in PARTS if base == "original" or part != "FrameLimit"}
    return cabin_sweep.lighting_settings(base, bool(quality))


def film(folder, seconds, gain):
    """The next `seconds` of the screen, and the game's presents beside them."""
    presents = [perf.PRESENTMON, "--process_name", perf.GAME, "--output_file", str(folder / "presents.csv")]
    presents += ["--qpc_time", "--no_console_stats", "--session_name", f"FF7Compare-{os.getpid()}"]
    presents += ["--timed", str(seconds + 1), "--terminate_after_timed"]
    if not gain:
        first, frequency = perf.qpc(), perf.qpc_frequency()
        timing = subprocess.run(presents, stdout=subprocess.DEVNULL, timeout=seconds + 30, check=False)
        ticks = [f"{i},{first + i * frequency // RATE},0" for i in range(int(seconds * RATE))]
        head = [f"# unfilmed, counter {frequency} a second", "frame,tick,present"]
        (folder / "film.csv").write_text("\n".join(head + ticks), encoding="utf-8")
        return timing.returncode == 0
    out, into = _winapi.CreatePipe(None, 1 << 26)  # (the usual pipe's 4 KB would cost a switch each)
    reading, writing = msvcrt.open_osfhandle(out, os.O_BINARY), msvcrt.open_osfhandle(into, os.O_BINARY)
    encode = [noise_session.FFMPEG[0], "-hide_banner", "-loglevel", "error", "-y"]
    encode += ["-f", "rawvideo", "-pix_fmt", "nv12", "-s", SIZE, "-r", str(RATE), "-i", "-"]
    encode += ["-c:v", "hevc_nvenc", "-preset", "p4", "-rc", "vbr", "-cq", "17", "-b:v", "0", "-g", "60"]
    encode += ["-color_range", "tv", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709"]
    monitor = subprocess.Popen(presents, stdout=subprocess.DEVNULL)
    encoder = subprocess.Popen([*encode, str(folder / "film.mkv")], stdin=reading)
    screen = subprocess.Popen(
        [str(ROOT / "build/screen_film.exe"), str(seconds), str(RATE), str(gain), str(folder / "film.csv")],
        stdout=writing,
        stderr=subprocess.PIPE,
        text=True,
    )
    os.close(reading)
    os.close(writing)
    said = screen.communicate(timeout=seconds + 60)[1].strip()
    codes = screen.returncode, encoder.wait(60), monitor.wait(30)
    print(f"film: {said}; ended with {codes}", flush=True)
    return codes == (0, 0, 0)


def record(args):
    if not perf.monitor_on():
        sys.exit(perf.NO_MONITOR)
    chapter = None if args.scene == "flight" else int(args.scene)
    save = chapter_tour.SAVE if chapter else ROOT / "build/test_saves/ch12_bronco_start.sav"

    def run(started):
        if chapter:
            for name, steps in chapter_tour.to_chapter(chapter).items():
                drive.carry_out(started, args.folder, name, steps)
        print(game.now(), args.mode, args.scene, flush=True)
        done = film(args.folder, args.seconds, 0 if args.unfilmed else args.gain)
        return done and game.game_in_front() and check_place.CRASH not in game.log_since(started)

    began = time.time()
    settings = settings_of(args.mode) | {"DumpFolder": str(args.folder)} if args.ini else settings_of(args.mode)
    done = check_place.replay(args.folder, save, run, settings | dict(pair.split("=", 1) for pair in args.ini))
    print(f"{args.folder.name}: {'done' if done else 'FAILED'} in {time.time() - began:.0f} s")
    return done


def times_of(folder):
    """The film's ticks and the pictures' presents, in seconds from its first tick, and that tick's counter."""
    with open(folder / "film.csv", encoding="utf-8") as f:
        frequency = int(f.readline().split("counter ")[1].split()[0])
        rows = np.array([[int(v) for v in line] for line in list(csv.reader(f))[1:]], np.int64)
    if not len(rows) or frequency <= 0 or rows.shape[1] < 3:
        raise ValueError("Missing or invalid film clock")
    first = rows[0, 1]
    return (rows[:, 1] - first) / frequency, (rows[:, 2] - first) / frequency, first, frequency


def presents_of(folder, *more):
    """Each present of the game's in the film's seconds, and how long it took (ms); more: other columns of
    PresentMon's."""
    first, frequency = times_of(folder)[2:]
    with open(folder / "presents.csv", encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    at = np.array([(int(r["TimeInQPC"]) - first) / frequency for r in rows])
    columns = ("MsBetweenPresents", *more)
    return at, *(np.array([float(r[c]) if r[c] not in ("", "NA") else np.nan for r in rows]) for c in columns)


def checked_times(folder, span):
    first, frequency = times_of(folder)[2:]
    _, ms, gpu, sample = bench_lighting.checked_presents(folder / "presents.csv", first, frequency, *span)
    cpu = np.array([float(r["MsCPUBusy"]) for r in sample])
    if not np.all(np.isfinite(cpu) & (cpu > 0)):
        raise ValueError("Missing CPU activity in the measured segment")
    return first, ms, gpu, cpu


def rates(ms):
    """Mean FPS and the rate over the slowest 1% of frames."""
    slowest = np.sort(ms)[-max(1, len(ms) // 100) :]
    return 1000 / ms.mean(), 1000 / slowest.mean()


def fps(args):
    if args.check:
        _, ms, gpu, cpu = checked_times(args.folder, args.span)
    else:
        at, ms, gpu, cpu = presents_of(args.folder, "MsGPUBusy", "MsCPUBusy")
        start, end = args.span or (0.0, times_of(args.folder)[0][-1])
        kept = (at >= start) & (at < end)
        ms, gpu, cpu = ms[kept], gpu[kept], cpu[kept]
        if not len(ms) or not np.all(np.isfinite(ms) & (ms > 0)):
            raise ValueError("Missing or invalid present intervals")
    mean, low = rates(ms)
    print(
        f"{args.folder.name}: {mean:.1f} fps, median {1000 / np.median(ms):.1f}, "
        f"the slowest 1% {low:.1f} fps ({len(ms)} frames in {ms.sum() / 1000:.1f} s); a frame "
        f"{ms.mean():.2f} ms, the graphics card {np.nanmean(gpu):.2f}, the processor {np.nanmean(cpu):.2f}"
    )
    return True


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    one = commands.add_parser("record")
    one.add_argument("folder", type=lambda p: Path(p).resolve())
    one.add_argument("mode")
    one.add_argument("scene")
    one.add_argument("--seconds", type=float, default=180)
    one.add_argument("--gain", type=float, default=1)
    one.add_argument("--unfilmed", action="store_true")
    one.add_argument("--ini", nargs="*", action="extend", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("fps")
    one.add_argument("folder", type=Path)
    one.add_argument("span", type=float, nargs="*")
    one.add_argument("--check", action="store_true")
    args = parser.parse_args()
    if args.command == "record":
        return 0 if record(args) else 1
    if (args.check or args.span) and (len(args.span) != 2 or not 0 <= args.span[0] < args.span[1]):
        parser.error("Give a timing interval FROM TO with 0 <= FROM < TO")
    try:
        return 0 if fps(args) else 1
    except (OSError, ValueError, KeyError, TypeError, IndexError, csv.Error) as error:
        sys.exit(f"{args.folder.name}: no timing to report. {error}")


if __name__ == "__main__":
    sys.exit(main())
