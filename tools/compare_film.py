"""The same moments of the game under each lighting, filmed at the screen's own rate for comparison videos and pictures
(shared analysis Python).

tools/compare_film.py record FOLDER MODE flight|party|CHAPTER [--seconds S] [--gain 1] [--unfilmed] [--ini KEY=VALUE ...]
                             [--addon BUILD] [--device-profile FILE]
tools/compare_film.py hold FOLDER flight|CHAPTER SHOT AFTER [--also SHOT AFTER ...] --light NAME[@SETTLE]:TOGGLES ...
                           [--seconds S] [--settle 1200] [--addon BUILD]
tools/compare_film.py stills FOLDER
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
        the session's own, what they dump in FOLDER (LampLog=3 for lamps_replay). Include DumpFolder= with
        timing overrides to suppress diagnostic writes. --unfilmed alone switches off the screen recording.
        party: use --seconds 40 --gain 2. From the cleared ship save's menu visit each portrait in Combat Settings.
hold    one moment of CHAPTER's opening in several lights: filmed with path tracing as record does (--seconds of it), and
        AFTER seconds into its shot number SHOT (the first is 1) the game's clock is held. There each --light, by the
        frame capturer's toggles ("fire2:path_traced=1,gi=1,reflections=1,fire_times=200"), has --settle presents to
        come to rest, or its own number of them ("fire2@300:..."), and is taken once. The exposure is held with the clock.
        --also: then the game goes on to a later moment, SHOT counted from the one before, for stills named NAME_2 (_3).
        The flight's shots are counted from its first one 2.5 s or more after a cut. --seconds 0 films nothing. Ends
        with the stills.
stills  the first frame of each of a session's captures (hold's, or a drive.py session's film= steps) as the film shows
        it: FOLDER/NAME-4k.png.
fps     frames a second between two seconds of the film (all of it without them): mean, median, the slowest 1%, and
        how long the graphics card and the processor worked on a frame. --check requires a complete FROM TO segment
        of independent flips, as used by tools/time_arms.sh.
"""

import argparse
import csv
import os
import re
import subprocess
import sys
import threading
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
import film as captured
import game
import game_clock
import noise_session
import perf_session as perf
from PIL import Image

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
CUTS = re.compile(r"^(\d\d):(\d\d):(\d\d):(\d{3}).*" + re.escape(check_cabin.CUT), re.M)
LOADED = 2.5  # seconds without a cut: a chapter's load is over (shots_of)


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


def scene_of(name):
    """The chapter of a scene's name (None: the flight), and the save to open it from."""
    if name == "flight":
        return None, ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not 1 <= int(name) <= chapter_tour.CHAPTERS:
        raise ValueError(f"Chapters run from 1 to {chapter_tour.CHAPTERS}")
    return int(name), chapter_tour.SAVE


PARTY_STEPS = ((4, ("down*2", "enter")), *((second, ("e",)) for second in range(10, 36, 5)))


def party_film(started, folder, seconds, gain):
    time.sleep(8)
    drive.in_front()
    filmed = []
    camera = threading.Thread(target=lambda: filmed.append(film(folder, seconds, gain)))
    zero = time.monotonic()
    camera.start()
    try:
        for at, steps in PARTY_STEPS:
            time.sleep(max(0, zero + at - time.monotonic()))
            if (
                not camera.is_alive()
                or time.monotonic() - zero > at + 1
                or check_place.CRASH in game.log_since(started)
            ):
                return False
            for action in drive.actions_of("party", steps):
                action(started)
    finally:
        camera.join()
    return filmed == [True]


def record(args):
    if not perf.monitor_on():
        sys.exit(perf.NO_MONITOR)
    if args.scene == "party":
        if args.seconds < 40:
            raise ValueError("The party portraits need at least 40 seconds")
        chapter, save = None, chapter_tour.SAVE
    else:
        chapter, save = scene_of(args.scene)

    def run(started):
        if chapter:
            for name, steps in chapter_tour.to_chapter(chapter).items():
                drive.carry_out(started, args.folder, name, steps)
        print(game.now(), args.mode, args.scene, flush=True)
        gain = 0 if args.unfilmed else args.gain
        if args.scene == "party":
            done = party_film(started, args.folder, args.seconds, gain)
        else:
            done = film(args.folder, args.seconds, gain)
        return done and game.game_in_front() and check_place.CRASH not in game.log_since(started)

    began = time.time()
    settings = settings_of(args.mode) | {"DumpFolder": str(args.folder)} if args.ini else settings_of(args.mode)
    settings.update(pair.split("=", 1) for pair in args.ini)
    done = check_place.replay(args.folder, save, run, settings, addon=args.addon, device_profile=args.device_profile)
    print(f"{args.folder.name}: {'done' if done else 'FAILED'} in {time.time() - began:.0f} s")
    return done


def cuts_of(text, since):
    """When a log's camera cuts after `since` came (seconds of the day)."""
    cuts = [int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000 for h, m, s, ms in CUTS.findall(text)]
    return [at for at in cuts if at >= since]


def shots_of(text, since):
    """When the shots of a chapter's opening began, by those cuts. The load makes a few cuts of its own within a second;
    the first shot comes after seconds of black."""
    cuts = cuts_of(text, since)
    first = next((i for i in range(1, len(cuts)) if cuts[i] - cuts[i - 1] >= LOADED), len(cuts))
    return cuts[first:]


def held_step(light, settle, moment=1):
    """A light's name and its step of the frame capturer's sequence: NAME[@SETTLE]:TOGGLES."""
    name, toggles = light.split(":", 1)
    name, _, own = name.partition("@")
    name += f"_{moment}" if moment > 1 else ""
    return name, f"{name}:1:{int(own or settle)}:{toggles}"


def hold(args):
    if not perf.monitor_on():
        sys.exit(perf.NO_MONITOR)
    moments = [(args.shot, args.after), *((int(shot), float(after)) for shot, after in args.also)]
    lights = [dict(held_step(light, args.settle, i) for light in args.light) for i in range(1, len(moments) + 1)]
    chapter, save = scene_of(args.scene)
    settings = settings_of("pt") | {"CaptureKey": str(drive.CAPTURE_KEY), "DumpFolder": str(args.folder)}
    settings |= {"CaptureSequence": "none:1:1"} | dict(pair.split("=", 1) for pair in args.ini)

    def until_moment(started, since, shot, after, shots_in):
        end = time.monotonic() + args.seconds + 120
        while time.monotonic() < end:
            shots = shots_in(game.log_since(started), since)
            if len(shots) >= shot:
                time.sleep(max(shots[shot - 1] + after - drive.day_second(), 0))
                late = drive.day_second() - shots[shot - 1] - after
                began = ", ".join(f"{at - shots[0]:.2f}" for at in shots)
                print(f"{game.now()} held in shot {shot}, {late:.2f} s late; the shots began at {began}", flush=True)
                return True
            time.sleep(0.05)
        print(f"{game.now()} no shot {shot}: {shots_in(game.log_since(started), since)}", flush=True)
        return False

    def run(started):
        since = drive.day_second()
        for name, steps in chapter_tour.to_chapter(chapter).items() if chapter else ():
            since = drive.day_second()
            drive.carry_out(started, args.folder, name, steps)
        filmed = [] if args.seconds else [True]
        camera = threading.Thread(target=lambda: filmed.append(film(args.folder, args.seconds, 1)))
        if args.seconds:
            camera.start()
        try:
            if not until_moment(started, since, *moments[0], shots_of):
                return False
            game_clock.set_step(game_clock.FROZEN)
        finally:
            if args.seconds:
                camera.join()
        drive.still(args.folder, "held", True)
        drive.capture(started, ";".join(lights[0].values()))
        for (shot, after), steps in zip(moments[1:], lights[1:], strict=True):
            game_clock.set_step(None)
            if not until_moment(started, drive.day_second() + 0.3, shot, after, cuts_of):
                return False
            game_clock.set_step(game_clock.FROZEN)
            drive.capture(started, ";".join(steps.values()))
        game_clock.set_step(None)
        return filmed == [True] and game.game_in_front() and check_place.CRASH not in game.log_since(started)

    began = time.time()
    done = check_place.replay(args.folder, save, run, settings, addon=args.addon)
    print(f"{args.folder.name}: {'done' if done else 'FAILED'} in {time.time() - began:.0f} s")
    return stills(args.folder) == sorted(name for steps in lights for name in steps) and done


def stills(folder):
    names = sorted(raw.stem for raw in folder.glob("*.raw") if raw.with_suffix(".json").exists())
    for name in names:
        picture = noise_session.to_sdr(captured.frame(*captured.load(folder, name)[:3], 0))
        Image.fromarray(picture).save(folder / f"{name}-4k.png")
    print(f"{folder.name}: stills of {', '.join(names) or 'nothing'}")
    return names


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
    trial = argparse.ArgumentParser(add_help=False)
    trial.add_argument("--addon", type=Path, help="Temporarily use this build with replay backup and restoration")
    one = commands.add_parser("record", parents=[trial])
    one.add_argument("--device-profile", type=Path, help="Use a backup ff7rebirthdevice.sav for this recording only")
    one.add_argument("folder", type=lambda p: Path(p).resolve())
    one.add_argument("mode")
    one.add_argument("scene")
    one.add_argument("--seconds", type=float, default=180)
    one.add_argument("--gain", type=float, default=1)
    one.add_argument("--unfilmed", action="store_true")
    one.add_argument("--ini", nargs="*", action="extend", default=[], metavar="KEY=VALUE")
    one = commands.add_parser("hold", parents=[trial])
    one.add_argument("folder", type=lambda p: Path(p).resolve())
    one.add_argument("scene")
    one.add_argument("shot", type=int)
    one.add_argument("after", type=float)
    one.add_argument("--also", nargs=2, action="append", default=[], metavar=("SHOT", "AFTER"))
    one.add_argument("--light", nargs="+", action="extend", required=True, metavar="NAME[@SETTLE]:TOGGLES")
    one.add_argument("--seconds", type=float, default=40)
    one.add_argument("--settle", type=int, default=1200)
    one.add_argument("--ini", nargs="*", action="extend", default=[], metavar="KEY=VALUE")
    commands.add_parser("stills").add_argument("folder", type=Path)
    one = commands.add_parser("fps")
    one.add_argument("folder", type=Path)
    one.add_argument("span", type=float, nargs="*")
    one.add_argument("--check", action="store_true")
    args = parser.parse_args()
    if args.command in ("record", "hold"):
        return 0 if {"record": record, "hold": hold}[args.command](args) else 1
    if args.command == "stills":
        return 0 if stills(args.folder) else 1
    if (args.check or args.span) and (len(args.span) != 2 or not 0 <= args.span[0] < args.span[1]):
        parser.error("Give a timing interval FROM TO with 0 <= FROM < TO")
    try:
        return 0 if fps(args) else 1
    except (OSError, ValueError, KeyError, TypeError, IndexError, csv.Error) as error:
        sys.exit(f"{args.folder.name}: no timing to report. {error}")


if __name__ == "__main__":
    sys.exit(main())
