"""What a switch does while the camera moves (smear, lag): orbit_session.py OUT_DIR --toggle NAME=VK [options]

Start it with the game in front, the party still, the camera where the test looks, and hands off the controls. For
each state (base, then NAME switched by its key, base again; --rounds times) it turns the camera with relative mouse
moves (--speed pixels every 1/100 s, to the right, for --seconds) while recording the screen in HDR (as
noise_session.py does: ffmpeg ddagrab, 16-bit float scRGB, each new frame once, at most --fps a second), keeps
recording --hold seconds after the turn (the history catching up), then turns the camera back without recording, so
that every state sees the same turn from the same start. With --move KEYS (e.g. W:S) it instead holds the first key
(Cloud runs forward, the camera following) and returns with the second; --speed 0 with it: no mouse turn. A switched
state is always switched back, and a held key always let go. With --manual nothing is injected: each state records
--seconds while the user plays (runs about, turns the camera), for the A/B of what a person does that a script cannot.
Then, per state, <state>-NN.png for every recorded frame (SDR, noise_session.py's mapping, half size; the raw frames
stay in OUT_DIR for full-size crops: delete them afterwards), and printed: how far the picture moved between the first
and last frame of the turn (the mean absolute difference of PQ luminance; near 0: the camera did not turn, so the game
took no injected mouse input), and each frame's mean absolute PQ difference from the same frame of the base state
before it (where the switched state differs as the camera moves; the two base states give its floor). orbit.json
also keeps each state's times (local, to the millisecond, as ReShade.log has them): its recording's start, and the turn's
(or held key's) start and end, to match an add-on's log lines to the take.
The ray tracing's reflections (stage 6, ReflectionsKey=128, F17, in its test sessions' ini: ours at the start):
--toggle gamerefl=0x80 (base ours, gamerefl-on the game's). A key that cycles more than two states: --cycle C (its
states) and --presses N (the switched state N presses from the base; back the other C - N), e.g. the ray tracing's
GlossyFormKey (230: build 57, build 56, the debug view): --toggle debug=0xE6 --cycle 3 --presses 2.
"""

import argparse
import ctypes
import json
import os
import subprocess
import sys
import time
from typing import Any

import shared_python  # noqa: F401

# isort: split
import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from noise_session import FFMPEG, FRAME_BYTES, frames_of, pq, to_sdr
from perf_session import NO_MONITOR, game_in_front, game_running, monitor_on, tap, wait_for_game

user32 = ctypes.WinDLL("user32", use_last_error=True)
MOUSEEVENTF_MOVE = 0x0001
STEP_SECONDS = 0.01


def turn(speed, seconds, tilt=False):
    """Relative mouse moves to the right (speed < 0: to the left), every STEP_SECONDS, while the game is in front; with
    `tilt` down (< 0: up)."""
    end = time.perf_counter() + seconds
    next_step = time.perf_counter()
    while time.perf_counter() < end:
        if game_in_front():
            user32.mouse_event(MOUSEEVENTF_MOVE, *((0, int(speed)) if tilt else (int(speed), 0)), 0, 0)
        next_step += STEP_SECONDS
        time.sleep(max(0.0, next_step - time.perf_counter()))


KEYEVENTF_KEYUP = 0x0002


def key(vk, down):
    """A letter key (W, A, S, D) down or up in the game, by its scan code as the keyboard sends it."""
    if vk == 0x1B:
        raise RuntimeError("Esc goes through perf_session.tap, which checks the Claude app takes no Esc as its Stop")
    scan = user32.MapVirtualKeyW(vk, 0)
    user32.keybd_event(vk, scan, 0 if down else KEYEVENTF_KEYUP, 0)


def clock():
    """Local time to the millisecond, as ReShade.log writes it (HH:MM:SS:mmm)."""
    now = time.time()
    return time.strftime("%H:%M:%S", time.localtime(now)) + f":{int(now * 1000) % 1000:03d}"


def move(args, forward, times=None):
    """The turn (--speed) and, with --move, its key held (the first going, the second coming back); with --manual only
    the wait while the user plays. `times` (a dict) gets the turn's start and end."""
    times = {} if times is None else times
    if args.manual:
        if forward:
            times["start"] = clock()
            time.sleep(args.seconds)
            times["end"] = clock()
        return
    held = None
    if args.move:
        held = ord(args.move.split(":")[0 if forward else 1].upper())
        wait_for_game(None, f"holding {args.move.split(':')[0 if forward else 1]}")
        key(held, True)
    times["start"] = clock()
    try:
        turn(args.speed if forward else -args.speed, args.seconds)
    finally:
        if held is not None:
            key(held, False)
        times["end"] = clock()


def record_turn(path, args, times):
    """Records while the camera turns (and Cloud runs, with --move) and for --hold seconds after; returns the frames
    recorded. `times` (a dict) gets the recording's start and the turn's start and end."""
    frames = int((args.seconds + args.hold) * args.fps) + 2
    cmd = [
        FFMPEG[0],
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        "-f",
        "lavfi",
        "-i",
        f"ddagrab=output_idx=0:framerate={args.fps}:output_fmt=16bit:dup_frames=0:draw_mouse=0",
        "-vf",
        "hwdownload,format=rgbaf16le",
        "-frames:v",
        str(frames),
        "-fps_mode",
        "passthrough",
        "-f",
        "rawvideo",
        path,
    ]
    recorder = subprocess.Popen(cmd)
    times["recording"] = clock()
    time.sleep(0.3)  # ffmpeg's first frame
    move(args, True, times)
    try:
        recorder.wait(timeout=args.hold + 30)
    except subprocess.TimeoutExpired:
        recorder.kill()
    return os.path.getsize(path) // FRAME_BYTES if os.path.exists(path) else 0


def luminance_pq(frame):
    return pq((0.2126 * frame[..., 0] + 0.7152 * frame[..., 1] + 0.0722 * frame[..., 2]) * 80.0)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out_dir")
    parser.add_argument("--toggle", required=True, metavar="NAME=VK[:ext]", help="the switch, e.g. gamerefl=0x80")
    parser.add_argument("--seconds", type=float, default=2.0, help="the turn's length (default 2)")
    parser.add_argument("--speed", type=float, default=6.0, help="mouse pixels every 1/100 s (default 6)")
    parser.add_argument("--hold", type=float, default=1.0, help="seconds recorded after the turn (default 1)")
    parser.add_argument("--fps", type=int, default=10, help="frames recorded a second at most (default 10)")
    parser.add_argument("--settle", type=float, default=3.0, help="seconds after a switch (default 3)")
    parser.add_argument("--rounds", type=int, default=1, help="times through base and switched (default 1)")
    parser.add_argument(
        "--move",
        default="",
        metavar="GO:BACK",
        help="movement keys held while turning, going and coming back (e.g. W:S; default none)",
    )
    parser.add_argument(
        "--manual", action="store_true", help="no injected input: each state records --seconds while the user plays"
    )
    parser.add_argument("--cycle", type=int, default=2, help="the states the key cycles through (default 2)")
    parser.add_argument(
        "--presses", type=int, default=1, help="presses from the base to the switched state (default 1)"
    )
    args = parser.parse_args()

    name, _, key = args.toggle.partition("=")
    vk_text, _, ext = key.partition(":")
    vk, extended = int(vk_text, 0), ext == "ext"
    if not 0 < args.presses < args.cycle:
        sys.exit("--presses must be between 1 and --cycle - 1")

    def press(times):
        for n in range(times):
            if n:
                time.sleep(0.3)  # the add-ons read the key once per frame
            if not tap(vk, extended, 600):
                return False
        return True

    if not FFMPEG:
        sys.exit("ffmpeg (Gyan.FFmpeg.Essentials, winget) not found")
    if not game_running():
        sys.exit("the game is not running")
    if not monitor_on():
        sys.exit(NO_MONITOR + ": nothing done")
    os.makedirs(args.out_dir, exist_ok=True)
    states = []
    for _r in range(args.rounds):
        states += ["base", name + "-on"]
    states.append("base")
    labels, switched = [], False
    try:
        for i, state in enumerate(states):
            want_on = state != "base"
            if want_on != switched:
                if not press(args.presses if want_on else args.cycle - args.presses):
                    sys.exit("the game never came back to the front")
                switched = want_on
                time.sleep(args.settle)
            label = f"{i}-{state}"
            raw = os.path.join(args.out_dir, label + ".raw")
            times = {}
            n = record_turn(raw, args, times)
            move(args, False)  # back to the start, not recorded
            time.sleep(1.0)
            labels.append((label, raw, n, times))
            print(f"{label}: {n} frames", flush=True)
    finally:
        if switched:
            print("switching back", flush=True)
            press(args.cycle - args.presses)
    report = {}
    base_frames = None
    for label, raw, n, times in labels:
        lum = []
        for j, frame in enumerate(frames_of(raw)):
            Image.fromarray(to_sdr(frame)[::2, ::2]).save(os.path.join(args.out_dir, f"{label}-{j:02d}.png"))
            lum.append(luminance_pq(frame).astype(np.float32))
        turned = int(args.seconds * args.fps)
        moved = float(np.mean(np.abs(lum[min(turned, len(lum) - 1)] - lum[0]))) if lum else 0.0
        entry: dict[str, Any] = {"frames": n, "moved": moved, "times": times}
        if label.endswith("-base"):
            if base_frames is not None:
                entry["from_base"] = [float(np.mean(np.abs(a - b))) for a, b in zip(lum, base_frames)]
            base_frames = lum
        elif base_frames is not None:
            entry["from_base"] = [float(np.mean(np.abs(a - b))) for a, b in zip(lum, base_frames)]
        report[label] = entry
        print(
            f"{label}: the picture moved {moved:.4f} PQ through the turn"
            + (
                ""
                if "from_base" not in entry
                else ", from the base before it per frame " + " ".join(f"{d:.4f}" for d in entry["from_base"])
            ),
            flush=True,
        )
    with open(os.path.join(args.out_dir, "orbit.json"), "w") as f:
        json.dump({"args": vars(args), "states": report}, f, indent=1)


if __name__ == "__main__":
    main()
