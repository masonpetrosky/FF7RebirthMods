"""Windows' HDR setting of the displays in use: windows_hdr.py status | off | on

The game takes HDR or SDR from Windows alone (its own bUseHDRDisplayOutput and r.HDR.EnableHDROutput change nothing), so
a test in SDR needs Windows' HDR off. That is a setting of the user's: only with their word for that test, the game
closed, and back on at its end (`switched_off` does both, whatever happens within). `status` changes nothing: it prints
for each display whether HDR is on, its bits, the brightness of SDR content and the mode it runs in.
"""

import contextlib
import ctypes
import sys
import time
from ctypes import wintypes

user32 = ctypes.windll.user32
ONLY_ACTIVE_PATHS = 2
GET_WHITE_LEVEL, GET_COLOR_INFO_2, SET_HDR_STATE = 11, 15, 16
HDR_SUPPORTED, HDR_WANTED = 1 << 4, 1 << 5
MODE_HDR = 2


class Luid(ctypes.Structure):
    _fields_ = [("low", wintypes.DWORD), ("high", wintypes.LONG)]


class Header(ctypes.Structure):
    _fields_ = [("type", ctypes.c_uint32), ("size", ctypes.c_uint32), ("adapter", Luid), ("id", ctypes.c_uint32)]


class ColorInfo(ctypes.Structure):
    _fields_ = [
        ("header", Header),
        ("flags", ctypes.c_uint32),
        ("encoding", ctypes.c_uint32),
        ("bits", ctypes.c_uint32),
        ("mode", ctypes.c_uint32),
    ]


class OneValue(ctypes.Structure):
    _fields_ = [("header", Header), ("value", ctypes.c_uint32)]


class Path(ctypes.Structure):
    """DISPLAYCONFIG_PATH_INFO, 72 bytes: of it only the target's adapter and id."""

    _fields_ = [
        ("source", ctypes.c_byte * 20),
        ("adapter", Luid),
        ("id", ctypes.c_uint32),
        ("rest", ctypes.c_byte * 40),
    ]


class DevMode(ctypes.Structure):
    _fields_ = [
        ("name", wintypes.WCHAR * 32), ("versions", wintypes.WORD * 2), ("size", wintypes.WORD),
        ("extra", wintypes.WORD), ("fields", wintypes.DWORD), ("position", ctypes.c_byte * 16),
        ("colors", ctypes.c_short * 5), ("form", wintypes.WCHAR * 32), ("log_pixels", wintypes.WORD),
        ("bits", wintypes.DWORD), ("width", wintypes.DWORD), ("height", wintypes.DWORD), ("flags", wintypes.DWORD),
        ("rate", wintypes.DWORD), ("rest", ctypes.c_byte * 32),
    ]  # fmt: skip


def _checked(code, what):
    if code:
        raise OSError(code, f"{what} failed")


def _targets():
    paths, modes = ctypes.c_uint32(), ctypes.c_uint32()
    _checked(
        user32.GetDisplayConfigBufferSizes(ONLY_ACTIVE_PATHS, ctypes.byref(paths), ctypes.byref(modes)), "The count"
    )
    path_room, mode_room = (Path * paths.value)(), (ctypes.c_byte * (64 * modes.value))()
    _checked(
        user32.QueryDisplayConfig(
            ONLY_ACTIVE_PATHS, ctypes.byref(paths), path_room, ctypes.byref(modes), mode_room, None
        ),
        "The list of displays",
    )
    return [(p.adapter, p.id) for p in path_room[: paths.value]]


def _ask(kind, target, request):
    request.header = Header(kind, ctypes.sizeof(request), target[0], target[1])
    _checked(user32.DisplayConfigGetDeviceInfo(ctypes.byref(request)), "The display's answer")
    return request


def mode():
    """The main display's width, height and refresh rate."""
    now = DevMode(size=ctypes.sizeof(DevMode))
    if not user32.EnumDisplaySettingsW(None, -1, ctypes.byref(now)):
        raise OSError("The display's mode is not to be had")
    return now.width, now.height, now.rate


def state():
    """Per display: whether it can do HDR, has it on, its bits and how bright white SDR content is (nits)."""
    displays = []
    for target in _targets():
        color = _ask(GET_COLOR_INFO_2, target, ColorInfo())
        white = _ask(GET_WHITE_LEVEL, target, OneValue())
        displays.append(
            {
                "id": target[1],
                "hdr_supported": bool(color.flags & HDR_SUPPORTED),
                "hdr_wanted": bool(color.flags & HDR_WANTED),
                "hdr_on": color.mode == MODE_HDR,
                "bits": color.bits,
                "sdr_white_nits": round(white.value * 80 / 1000),
            }
        )
    return displays


def set_hdr(on, ids):
    """Windows' HDR on or off for the displays of these ids, and wait until it is so."""
    for target in _targets():
        if target[1] in ids:
            request = OneValue(Header(SET_HDR_STATE, ctypes.sizeof(OneValue), target[0], target[1]), int(on))
            _checked(user32.DisplayConfigSetDeviceInfo(ctypes.byref(request)), "The switch")
    for _ in range(40):
        time.sleep(0.5)
        if all(d["hdr_on"] == on for d in state() if d["id"] in ids):
            return
    raise OSError(f"HDR is not {'on' if on else 'off'} after 20 s")


@contextlib.contextmanager
def switched_off():
    """HDR off on every display that has it on, and on again at the end, checked against how it was before."""
    before, before_mode = state(), mode()
    ids = [d["id"] for d in before if d["hdr_on"]]
    if not ids:
        raise OSError("HDR is off already")
    try:
        set_hdr(False, ids)
        yield
    finally:
        set_hdr(True, ids)
        time.sleep(2)
        same = state() == before and mode() == before_mode
        print("HDR is back on, " + ("everything as it was" if same else f"but it was {before}, {before_mode}"))


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in ("status", "off", "on"):
        sys.exit(__doc__)
    if sys.argv[1] != "status":
        on = sys.argv[1] == "on"
        set_hdr(on, [d["id"] for d in state() if d["hdr_supported"] and d["hdr_on"] != on])
    print("{} x {} at {} Hz".format(*mode()))
    for display in state():
        print(display)


if __name__ == "__main__":
    main()
