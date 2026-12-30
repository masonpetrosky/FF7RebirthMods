"""The running game's clock, for pictures of one pose under several settings: game_clock.py freeze | step FPS | run

The engine has a switch of its own for a fixed time step (FApp::bUseFixedTimeStep, read by
UEngine::UpdateTimeAndHandleMaxTickRate at 0x794218): with it every frame moves the game on by the same time, however
long it took. freeze: by next to nothing, so people, hair and camera stand still while frames go on being drawn (the
camera's jitter and DLSS go on). A world takes no step below its own least one (AWorldSettings::MinUndilatedFrameTime,
0.5 ms: at 170 frames a second a twelfth of the real speed), so that goes down too, in every level loaded (3 s). step 60: each frame a 60th of a second, so a film's motion does not depend on the
frame rate. run: the real clock again. For sessions of ours only (tools/drive.py has them as steps): it writes to the
game's memory, where the code that reads the switch is the known one, and nothing of it outlives the game.
"""

import ctypes
import struct
import sys

from inspection import memread

SWITCH_READ = 0x7942C3, bytes.fromhex("803d"), 7  # cmp byte ptr [rip + bUseFixedTimeStep], 0
STEP_READ = 0x7942F9, bytes.fromhex("c5fb1005"), 8  # vmovsd xmm0, qword ptr [rip + FixedDeltaTime]
FROZEN = 1e-10  # seconds a frame (0 would be divided by)
LEAST = 0.0005, 8e-05
# A world's settings hold the least and most global time dilation, two more limits, then two pairs of a least and a most
# step (what the second is for is not known: with the first alone a pose still crept on at a hundredth of its speed).
LIMITS = (0.0001, 128.0, 0.1, 16.0), 0.1


class Region(ctypes.Structure):
    _fields_ = [("base", ctypes.c_void_p), ("allocation", ctypes.c_void_p), ("allocation_protect", ctypes.c_uint32),
                ("partition", ctypes.c_uint16), ("size", ctypes.c_size_t), ("state", ctypes.c_uint32),
                ("protect", ctypes.c_uint32), ("type", ctypes.c_uint32)]  # fmt: skip


def places(game, wanted):
    """Where the game's own memory (private, committed, read and write) holds these bytes."""
    region, at, found = Region(), 0, []
    query = memread.k32.VirtualQueryEx
    query.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(Region), ctypes.c_size_t]
    while query(game, at, ctypes.byref(region), ctypes.sizeof(region)):
        base, at = region.base or 0, (region.base or 0) + region.size
        if (region.state, region.type, region.protect) != (0x1000, 0x20000, 4):
            continue
        for start in range(base, at, 64 << 20):
            try:
                data = memread.read(game, start, min(at - start, 64 << 20))
            except OSError:  # (given back meanwhile)
                break
            i = data.find(wanted)
            while i >= 0:
                found.append(start + i)
                i = data.find(wanted, i + 4)
    return found


def set_least(game, old, new):
    before, after = LIMITS
    found = places(game, struct.pack("<7f", *before, old[0], after, old[1]))
    for where in found:
        write(game, where + 4 * len(before), struct.pack("<3f", new[0], after, new[1]))
    return len(found)


def address(game, base, site):
    rva, code, size = site
    found = memread.read(game, base + rva, size)
    if found[: len(code)] != code:
        raise RuntimeError(f"the game's code at {rva:x} is not the known one")
    return base + rva + size + struct.unpack_from("<i", found, len(code))[0]


def write(game, where, data):
    done = ctypes.c_size_t()
    if not memread.k32.WriteProcessMemory(
        game, ctypes.c_void_p(where), data, len(data), ctypes.byref(done)
    ) or done.value != len(data):
        raise OSError(f"write failed at {where:x}")


def set_step(seconds):
    """Every frame moves the game on by `seconds`; None: by the real time again."""
    game, base = memread.open_game(write=True)
    try:
        # The switch first: the search for the worlds' least step takes seconds, a cutscene's shot no longer.
        switch, step = address(game, base, SWITCH_READ), address(game, base, STEP_READ)
        if seconds is not None:
            write(game, step, struct.pack("<d", seconds))
        write(game, switch, bytes([seconds is not None]))
        if seconds == FROZEN:
            set_least(game, LEAST, (FROZEN, FROZEN))
        else:
            set_least(game, (FROZEN, FROZEN), LEAST)
    finally:
        memread.k32.CloseHandle(game)


def main():
    what = sys.argv[1] if len(sys.argv) > 1 else ""
    if what not in ("freeze", "step", "run"):
        sys.exit(__doc__)
    set_step({"freeze": FROZEN, "run": None}[what] if what != "step" else 1.0 / float(sys.argv[2]))


if __name__ == "__main__":
    main()
