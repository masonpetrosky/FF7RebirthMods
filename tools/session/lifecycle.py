"""Drive one attributed replay. The caller holds the profile lock across each transition."""

import re
import time
from collections.abc import Callable
from dataclasses import dataclass

from cpu_tools import hang_dump

DEVICE_LINE = "Ray Tracing: Device"
PLAIN_DEVICE_LINE = "Redirecting D3D12CreateDevice"  # ReShade's own, 3 s before the ray tracing's
# The ray tracing off for the session (Ray Reconstruction cannot run, known at its load): no line of its follows.
SESSION_OFF_LINE = "tracing stays off this session"
STUCK_EXIT_LINE = "crashed while closing and left its process behind"  # common/addon.hpp, stuck_exit
CLOSING_FAULT = re.compile(r"crashed while closing, at exe\+0x([0-9a-f]+)")  # and its SayFault
# With Capture=0 the manager never starts, even when the ray tracing part and Ray Reconstruction load.
CAPTURE_OFF_LINE = re.compile(r"Ray Tracing: Loaded, built from commit .*; capture off, survey every ")
# The lighting-only profile never needs the experimental probes' lamp survey.
WORLD_LINE = re.compile(
    r"Lamps \((?:at the probes' hits|logged only)\): local light draws [1-9]|(?:Ray|Path) tracing waits for Ray Reconstruction"
    r"|(?:Sun shadows ours: sun draws \d+|AO ours \([^\n]+?readers after them \d+), our passes [1-9]"
)


def title_inputs(row):
    """Key, extended, seconds to wait. The load list starts at the newest save and wraps on Up."""
    enter = (0x0D, False, 4.0)
    if row is None:
        return [enter] * 3
    if not row:
        raise ValueError("Rows count from 1 or -1")
    down = (0x28, True, 0.4)
    up = (0x26, True, 0.4)
    select = [down] * (row - 1) if row > 0 else [up] * -row
    return [enter, down, enter, *select, enter]


@dataclass(frozen=True)
class Session:
    now: Callable[[], str]
    game_running: Callable[[], bool]
    session_crashed: Callable[[], bool]
    log_since: Callable[[float], str]


@dataclass(frozen=True)
class Launch(Session):
    wait_for_process: Callable[[float, float], bool]
    claim: Callable[[], bool]
    owns_process: Callable[[], bool]
    wait_for: Callable[[float, Callable[[str], bool], float, str], bool]
    bring_game_to_front: Callable[[], bool]
    tap: Callable[[int, bool, int], bool]
    game_in_front: Callable[[], bool]


def enter_world(io: Launch, args, started: float) -> int:
    if not io.wait_for_process(started, args.launch_timeout):
        return 1
    device_line, said = (
        (PLAIN_DEVICE_LINE, "ReShade has the game's device")
        if args.plain
        else (DEVICE_LINE, "the ray tracing has its device")
    )
    if not io.wait_for(started, lambda text: device_line in text or SESSION_OFF_LINE in text, 240, said):
        return 1
    if not args.plain and SESSION_OFF_LINE in io.log_since(started):
        print(f"{io.now()} the ray tracing is off for the session: the world by the clock", flush=True)
        args.plain = True
    if not io.claim():  # Wait for the final PID after the launcher hands off.
        return 1
    if args.title:
        return 0
    time.sleep(19.0 if args.plain else 16.0)  # the logos, to the title's prompt
    if io.session_crashed():
        return 3
    if not io.game_running():
        print(f"{io.now()} the game ended before the title")
        return 1
    if not io.owns_process():
        return 1
    if not io.bring_game_to_front():
        print(f"{io.now()} the game did not come in front", flush=True)
    inputs = title_inputs(args.load_row)
    for press, (vk, extended, delay) in enumerate(inputs, 1):
        key = {0x0D: "Enter", 0x26: "Up", 0x28: "Down"}[vk]
        if not io.owns_process() or not io.tap(vk, extended, 30):
            print(f"{io.now()} {key} {press} not sent: the game was not in front", flush=True)
            return 1
        print(f"{io.now()} {key} {press}", flush=True)
        # Only the load-transition recorder needs control before the fade.
        # The replay still owns the save, foreground check and close sequence.
        if press == len(inputs) and getattr(args, "record_load", False):
            return 0
        time.sleep(delay)
    if args.plain or CAPTURE_OFF_LINE.search(io.log_since(started)):
        time.sleep(12.0)
        if io.session_crashed():
            return 3
        if not io.game_running():
            print(f"{io.now()} the game ended during the load")
            return 1
        print(f"{io.now()} in the world by the clock (no line of the ray tracing's to say so)", flush=True)
    elif not io.wait_for(started, lambda text: WORLD_LINE.search(text) is not None, args.world_timeout, "in the world"):
        return 1
    time.sleep(5.0)  # the fade in
    if args.settle > 0:
        print(f"{io.now()} in the world; {args.settle:.0f} s for its loading to settle", flush=True)
        time.sleep(args.settle)
    if not io.owns_process():
        return 1
    print(f"{io.now()} the game in front: {io.game_in_front()}", flush=True)
    return 0


@dataclass(frozen=True)
class Shutdown(Session):
    settle_saves: Callable[[], bool]
    exit_crash: Callable[[float], int]
    write_dump: Callable[[int], str | None]
    force_close: Callable[[tuple[int, float]], int]


def await_exit(io: Shutdown, process: tuple[int, float], asked: float, force: bool) -> int:
    end = time.time() + 60
    dump = None
    while time.time() < end:
        if not io.game_running():
            print(f"{io.now()} the game closed")
            if not io.settle_saves():
                return 1
            log = io.log_since(asked)
            fault = CLOSING_FAULT.search(log)
            if fault:
                known = int(fault[1], 16) in hang_dump.RIG_FAULTS
                print(f"{io.now()} THE GAME CRASHED WHILE CLOSING, at exe+0x{fault[1]}; the add-on ended it")
                if known:
                    print(f"{io.now()} Its FRigVMMemoryContainer shutdown fault (docs/one-addon.md).")
                return 3
            if STUCK_EXIT_LINE in log:
                print(f"{io.now()} THE GAME CRASHED WHILE CLOSING; the add-on ended it (its threads: {dump})")
                if hang_dump.rig_exit_in(dump):
                    print(f"{io.now()} Found FRigVMMemoryContainer shutdown faults in the dump (docs/one-addon.md).")
                return 3
            return 3 if io.session_crashed() else io.exit_crash(asked)
        if dump is None and time.time() > end - 30:  # an exit takes 3 to 5 s, and the add-on ends a stuck one after 45
            dump = io.write_dump(process[0])
        time.sleep(1.0)
    if force:
        return io.force_close(process)
    print(f"{io.now()} the game did not close in 60 s (close --force ends it)")
    return 1
