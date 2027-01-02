"""The game driven step by step in one session, by hand or from a list of steps (shared analysis Python).

tools/drive.py open FOLDER game|default|rt|pt [--quality] --save FILE [--minutes 8] [--steps FILE] [--addon FILE]
                    [--ini KEY=VALUE or SECTION/KEY=VALUE ...]
tools/drive.py send FOLDER NAME [STEP ...]

open  starts the game with that save and that lighting (cabin_sweep.lighting_settings), carries out the steps it is sent
      (or, with --steps, those of a file: one "NAME STEP ..." a line, # for a note) and closes the game after "done",
      the last line or --minutes: the settings and saves go back as they were (check_place.replay). Run it in the
      background and send it steps; what works once becomes a file of steps, the same for every lighting.
send  carries out the steps in the open session and prints the picture taken after them, FOLDER/NAME.jpg.

Steps: a key by its name, *N to repeat it (enter, up, down, left, right, space, tab, back, shift, f2, f3, home, a letter or
a number, and f15, f16, f17 and k233 for what --ini binds to them); hold=KEYS,SECONDS (letters held together);
face=HEADING (the camera turned until it looks that way, to a degree or two: what the add-on's log calls its heading,
printed with every step while our GI is on); tilt=PITCH (the
same up and down, + up, as far as the game lets it); turn=SPEED,SECONDS (turned blindly, pixels every 1/100 s, - to the
left: a slow frame loses some of it); move=X,Y (the pointer, in the pixels of the pictures this makes, 1280 x 720: home
opens ReShade's window, and what is clicked there goes back with the settings at the close); click, rightclick;
wait=SECONDS; freeze, step=FPS, run (the game's clock: tools/game_clock.py);
ini=SECTION/KEY=VALUE (in the installed ini, for an add-on key that reads it again);
film=SEQUENCE (the frame capturer's, "name:frames:settle:toggles;...", waited for: RayTracing/src/gpu/frame_capture.hpp has
its rules; every step of it starts from the session's own settings, so each names its whole lighting and its own crop);
big (this step's picture at full size as well). Use esc for the main menu and r there for the save list.

The cleared game's save (build/test_saves/cleared_ship.sav) opens in the main menu: Cloud's close-up in the scene's own
light, and with "up enter", "down*2 enter", "enter", "down*(N-1) enter", "enter", "up enter" the start of Chapter N.
"""

import argparse
import math
import re
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import shared_python  # noqa: F401

# isort: split
import cabin_sweep
import check_place
import game
import game_clock
import installed_ini
import noise_session
import orbit_session
import perf_session
from PIL import Image

KEYS = {
    "esc": 0x1B,
    "enter": 0x0D, "space": 0x20, "back": 0x08, "tab": 0x09, "shift": 0x10, "up": 0x26, "down": 0x28, "left": 0x25,
    "right": 0x27, "home": 0x24, "f2": 0x71, "f3": 0x72, "f6": 0x75, "f8": 0x77, "f9": 0x78,
    # Test keys, for what the session's --ini gives them (docs/keys.md): no keyboard here has them.
    "f15": 0x7E, "f16": 0x7F, "f17": 0x80, "k233": 233,
    **{c: ord(c.upper()) for c in "abcdefghijklmnopqrstuvwxyz0123456789"},
}  # fmt: skip
EXTENDED = ("up", "down", "left", "right", "home")
PICTURE = (1280, 720)
CAMERA = re.compile(
    r"^(\d\d):(\d\d):(\d\d):(\d{3}).*?Camera at (\S+) (\S+) (\S+), heading (\S+), pitch (-?\d+\.\d)", re.M
)
CAPTURE_KEY = 220
CAPTURE_ENDS = ("Capture done:", "Frame capture cancelled", "Frame capture sequence rejected", check_place.CRASH)
CAPTURE_BEGINS = "Frame capture step 1/"


def in_front():
    if not perf_session.game_in_front() or perf_session.modifiers_held():
        raise RuntimeError("The game is not in front, or a modifier key is held")


def still(folder, name, big=False):
    in_front()
    raw = folder / "still.tmp"
    try:
        noise_session.record(str(raw), 1, timeout=10)
    except subprocess.SubprocessError:
        print(f"{name}: no picture of the screen")  # (a look for the driver only: the session goes on)
        return
    picture = Image.fromarray(noise_session.to_sdr(next(noise_session.frames_of(raw))))
    raw.unlink()
    if big:
        picture.save(folder / f"{name}-4k.png")
    picture.resize(PICTURE, Image.Resampling.LANCZOS).save(folder / f"{name}.jpg", quality=93)


def press(name, times=1):
    for _ in range(times):
        in_front()
        if not perf_session.tap(KEYS[name], name in EXTENDED, 0):
            raise RuntimeError(f"{name} did not reach the game")
        time.sleep(0.7 if name in ("enter", "tab", "space", "back") else 0.35)


def click(down, up):
    in_front()
    perf_session.user32.mouse_event(down, 0, 0, 0, 0)
    time.sleep(0.08)
    perf_session.user32.mouse_event(up, 0, 0, 0, 0)
    time.sleep(0.5)


def hold(keys, seconds):
    try:
        for key in keys:
            orbit_session.key(KEYS[key], True)
        until = time.monotonic() + seconds
        while time.monotonic() < until:
            in_front()
            time.sleep(0.05)
    finally:
        for key in keys:
            orbit_session.key(KEYS[key], False)


def apart(heading, other):
    """From `other` to `heading` the short way round: degrees, + to the right."""
    return (heading - other + 180) % 360 - 180


def cameras(text):
    """The camera in each of the add-on's lines of a log: seconds of the day, x, y, z (cm), heading, pitch."""
    return [
        (int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000, *map(float, rest))
        for h, m, s, ms, *rest in CAMERA.findall(text)
    ]


def day_second():
    """Now as a log's lines have it: seconds of the day."""
    at = time.time()
    now = time.localtime(at)
    return now.tm_hour * 3600 + now.tm_min * 60 + now.tm_sec + at % 1


def looks(started, after=0.4):
    """The camera in the first of those lines written `after` seconds from now or later (once a second in a session)."""
    wanted = day_second() + after

    def late():
        return [c for c in cameras(game.log_since(started)[-60000:]) if c[0] >= wanted]

    if not game.wait_for(started, lambda _: late(), 6, "the camera in the log"):
        raise RuntimeError("The log has no camera (our GI off?)")
    return late()[0][1:]


def aim(started, wanted, tilt=False):
    """Turns the camera until it looks that way (its heading, or with `tilt` its pitch: as far as that goes). What a
    pixel of the mouse turns it by is learned on the way."""
    axis, degrees = (4, -0.05) if tilt else (3, 0.05)
    at = looks(started, 0.0)[axis]
    for _ in range(10):
        off = apart(wanted, at)
        if abs(off) <= 1.5:
            return
        pixels = off / degrees
        steps = max(2, min(300, math.ceil(abs(pixels) / 40)))
        speed = max(1, min(40, round(abs(pixels) / steps))) * (1 if pixels > 0 else -1)
        in_front()
        orbit_session.turn(speed, steps * orbit_session.STEP_SECONDS, tilt)
        before, at = at, looks(started)[axis]
        turned = apart(at, before) / (speed * steps)
        if tilt and abs(apart(at, before)) < 0.2:
            print(f"    the camera tilts to {at:.1f} and no further", flush=True)
            return
        if abs(apart(at, before)) > 1:
            degrees = math.copysign(min(max(abs(turned), 0.002), 0.5), turned)
    raise RuntimeError(f"The camera looks to {at:.1f} and not to {wanted:.1f}")


def capture(started, sequence, limit=0.0):
    """One sequence of the frame capturer. The ini has it only until the add-on has read it. With `limit` it is ended
    after that many seconds, what it holds then kept: a film of cuts that may be fewer than it asks for."""
    before = len(game.log_since(started))
    # Each step waits for its settle and films its frames, in presents: 40 a second is as slow as a mode gets.
    presents = sum(int(n) for step in sequence.split(";") for n in step.split(":")[1:3])
    usual = installed_ini.value(installed_ini.RAY_TRACING, "CaptureSequence")
    installed_ini.set_value(installed_ini.RAY_TRACING, "CaptureSequence", sequence)

    def ended(text):
        return any(end in text[before:] for end in CAPTURE_ENDS)

    def begun(text):
        return CAPTURE_BEGINS in text[before:] or ended(text)

    # (Pressed again only when no line says that it began: a second press would end it.)
    try:
        began = False
        for _ in range(3):
            if perf_session.tap(CAPTURE_KEY, False, 5) and game.wait_for(started, begun, 6, "the capture's begin"):
                began = True
                break
    finally:
        installed_ini.set_value(installed_ini.RAY_TRACING, "CaptureSequence", usual)
    if not began:
        raise RuntimeError("The capture key did not reach the game")

    if not game.wait_for(started, ended, limit or 60 + presents / 40, "the capture"):
        if not limit or not perf_session.tap(CAPTURE_KEY, False, 5):
            raise RuntimeError("No capture")
        if not game.wait_for(started, ended, 60, "the capture's end"):
            raise RuntimeError("The capture did not end")
    ends = [line for line in game.log_since(started)[before:].splitlines() if any(end in line for end in CAPTURE_ENDS)]
    for line in ends:
        print(line[line.find("Ray Tracing: ") + 13 :], flush=True)
    if "Capture done:" not in ends[0] and not (limit and "cancelled" in ends[0]):
        raise RuntimeError(ends[0][ends[0].find("Ray Tracing: ") + 13 :])


def key_of(step):
    """The key of a step and how often it is pressed: "down*3" is ("down", 3)."""
    key, _, times = step.partition("*")
    if key not in KEYS:
        raise ValueError(f"no such step: {step}")
    return key, int(times or 1)


def turn(speed, seconds):
    in_front()
    orbit_session.turn(speed, seconds)


def move(place):
    """The pointer to a place of the screen, as shares of it."""
    in_front()
    # (Windows gives this process the screen's size and takes the pointer's place in the same scaled pixels.)
    screen = [perf_session.user32.GetSystemMetrics(axis) for axis in (0, 1)]
    perf_session.user32.SetCursorPos(*(round(at * size) for at, size in zip(place, screen, strict=True)))
    time.sleep(0.3)


def action_of(step, more=None):
    """What a step does, to be called with the session's start. A step there is none of, or with a value it cannot
    have, is a ValueError here, before anything is pressed. `more`: steps of another tool's own, by name, each called
    with what stands after its "="."""
    what, _, value = step.partition("=")
    if what == "wait":
        seconds = min(float(value), 120.0)
        return lambda _started: time.sleep(seconds)
    if what == "hold":
        keys, seconds = value.split(",")
        for key in keys:
            key_of(key)
        for_seconds = min(float(seconds), 20.0)
        return lambda _started: hold(keys, for_seconds)
    if what == "turn":
        speed, seconds = value.split(",")
        counts, for_seconds = int(speed), min(float(seconds), 6.0)
        return lambda _started: turn(counts, for_seconds)
    if what in ("face", "tilt"):
        angle = float(value)
        return lambda started: aim(started, angle, what == "tilt")
    if what == "move":
        place = [float(v) / size for v, size in zip(value.split(","), PICTURE, strict=True)]
        return lambda _started: move(place)
    if what == "film":
        if any(len(part.split(":")) < 3 for part in value.split(";")):
            raise ValueError(f"a film's step is name:frames:settle:toggles, not {value}")
        return lambda started: capture(started, value)
    if what == "ini":
        where, _, setting = value.partition("=")
        section, _, key = where.rpartition("/")
        return lambda _started: installed_ini.set_value(section or installed_ini.RAY_TRACING, key, setting)
    if what in ("freeze", "step", "run"):
        seconds = game_clock.FROZEN if what == "freeze" else 1.0 / float(value) if what == "step" else None
        return lambda _started: game_clock.set_step(seconds)
    if what in ("click", "rightclick"):
        return lambda _started: click(*((0x0002, 0x0004) if what == "click" else (0x0008, 0x0010)))
    if more and what in more:
        return lambda _started: more[what](value)
    if what == "big":  # (the picture after the steps, at full size: carry_out)
        return lambda _started: None
    key, times = key_of(step)
    return lambda _started: press(key, times)


def actions_of(name, steps, more=None):
    """Those of one line of steps; one that cannot be is named with its line."""
    actions = []
    for step in steps:
        try:
            actions.append(action_of(step, more))
        except ValueError as error:
            raise ValueError(f"{name}: {step}: {error}") from error
    return actions


def carry_out(started, folder, name, steps, more=None):
    actions = actions_of(name, steps, more)
    print(game.now(), name, *steps, flush=True)
    for action in actions:
        action(started)
    still(folder, name, "big" in steps)
    if known := cameras(game.log_since(started)[-60000:]):
        _, x, y, z, heading, pitch = known[-1]
        print(f"    camera {x:.0f} {y:.0f} {z:.0f}, heading {heading:.1f}, pitch {pitch:.1f}", flush=True)


def follow(started, folder, minutes, planned, windows, more=None):
    """The steps of a session, `planned` or as they are sent. `windows` takes those that change the ini: ReShade's
    window, and ini=."""
    until = time.monotonic() + 60.0 * minutes
    for name, *steps in planned:
        windows.extend(step for step in steps if step == "home" or step.startswith("ini="))
        carry_out(started, folder, name, steps, more)
    command = folder / "send.txt"
    while not planned and time.monotonic() < until:
        if check_place.CRASH in game.log_since(started) or not game.game_running():
            return False
        if not command.exists():
            time.sleep(0.15)
            continue
        name, *steps = command.read_text(encoding="utf-8").split("\n")
        command.unlink()
        if name == "done":
            break
        answer = "ok"
        windows.extend(step for step in steps if step == "home" or step.startswith("ini="))
        try:
            carry_out(started, folder, name, steps, more)
        except (RuntimeError, ValueError, KeyError) as error:
            answer = f"failed: {error}"
            print(answer, flush=True)
        (folder / "sent.txt").write_text(answer, encoding="utf-8")
    return True


def planned_steps(path):
    lines = path.read_text(encoding="utf-8").splitlines() if path else []
    return [line.split() for line in lines if line.strip() and not line.startswith("#")]


def open_session(args):
    settings = cabin_sweep.lighting_settings(args.mode, args.quality)
    settings.update(CaptureKey=str(CAPTURE_KEY), DumpFolder=str(args.folder.resolve()), CaptureSequence="none:1:1")
    settings.update(dict(pair.split("=", 1) for pair in args.ini))
    planned = planned_steps(args.steps)
    for name, *steps in planned:
        actions_of(name, steps)  # (a mistake in them is known before the game is started)
    windows = []

    def run(started):
        still(args.folder, "start")
        return follow(started, args.folder, args.minutes, planned, windows)

    return check_place.replay(args.folder, args.save, run, settings, own_window=lambda: bool(windows), addon=args.addon)


def send(args):
    answer = args.folder / "sent.txt"
    answer.unlink(missing_ok=True)
    waiting = args.folder / "send.new"
    waiting.write_text("\n".join([args.name, *args.step]), encoding="utf-8")
    waiting.replace(args.folder / "send.txt")
    if args.name == "done":
        return True
    until = time.monotonic() + 900
    while not answer.exists():
        if time.monotonic() > until:
            print("no answer: is the session open?")
            return False
        time.sleep(0.1)
    time.sleep(0.1)
    said = answer.read_text(encoding="utf-8")
    print(said, args.folder / f"{args.name}.jpg")
    return said == "ok"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    opening = commands.add_parser("open")
    opening.add_argument("folder", type=Path)
    opening.add_argument("mode", choices=("game", "default", "rt", "pt"))
    opening.add_argument("--quality", action="store_true")
    opening.add_argument("--save", type=Path, required=True)
    opening.add_argument("--minutes", type=float, default=8.0)
    opening.add_argument("--steps", type=Path)
    opening.add_argument("--addon", type=Path, help="temporarily swap the combined add-on for this session")
    opening.add_argument("--ini", action="extend", nargs="*", default=[])
    sending = commands.add_parser("send")
    sending.add_argument("folder", type=Path)
    sending.add_argument("name")
    sending.add_argument("step", nargs="*")
    args = parser.parse_args(argv)
    return 0 if (open_session if args.command == "open" else send)(args) else 1


if __name__ == "__main__":
    sys.exit(main())
