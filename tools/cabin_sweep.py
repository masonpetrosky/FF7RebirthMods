"""Capture the Chapter 12 opening continuously for cross-shot comparisons (shared analysis Python)."""

import argparse
import sys
from pathlib import Path

import check_cabin as cabin
import check_place
import film
import frame_capture
import game
import installed_ini
import numpy as np


def replay(folder, control):
    save = cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not save.is_file() or installed_ini.value(installed_ini.RAY_TRACING, "CaptureKey") != "220":
        raise ValueError("Expected the Chapter 12 test save and CaptureKey=220")
    enabled = "0" if control else "1"
    settings = {
        "CaptureSequence": f"sweep:1140:1:scale=2,every={10 if control else 5}",
        "DumpFolder": str(folder),
        "Capture": enabled,
        "Enabled": enabled,
        "PathTraced": "1",
        "LogSeconds": "1",
    }

    def record(started):
        initial = game.log_since(started)
        if ("; capture off," if control else "; capture on,") not in initial or not game.tap(220, False, 0):
            return False
        done = "Frame capture step written: sweep ("
        if not game.wait_for(
            started,
            lambda s: any(key in s for key in (done, "Frame capture cancelled", check_place.CRASH)),
            190,
            "opening sweep",
        ):
            return False
        log = game.log_since(started)
        return done in log and check_place.CRASH not in log and (control or check_place.healthy(log, len(initial)))

    if not check_place.replay(folder, save, record, settings):
        return False
    load(folder, control)
    return True


# Time from cut, name and patch in the 1920 by 1080 recording. Inspect the same
# location on both sweeps. No interpolation across gesture or camera changes.
PATCHES = {
    14: [
        (0.65, "neck", (1686, 488, 1760, 552)),
        (0.65, "arm", (1772, 768, 1816, 800)),
        (0.65, "temple", (1606, 400, 1622, 452)),
        (2.7, "neck", (1624, 412, 1682, 454)),
        (2.7, "arm", (1746, 616, 1796, 652)),
    ],
    16: [
        (0.5, "neck", (1368, 216, 1410, 254)),
        (0.5, "upper arm", (1426, 366, 1466, 410)),
        (0.5, "arm rim", (1370, 472, 1394, 500)),
        (2, "forehead", (1292, 187, 1318, 219)),
        (2, "neck", (1380, 203, 1410, 235)),
        (2, "upper arm", (1414, 359, 1446, 397)),
        (2, "arm rim", (1358, 469, 1380, 497)),
        (1.35, "neck", (1368, 214, 1404, 246)),
        (1.35, "upper arm", (1414, 370, 1444, 410)),
        (2.26, "forehead", (1284, 204, 1318, 222)),
        (2.26, "cheek", (1308, 248, 1328, 272)),
    ],
    19: [
        (3.1, "forehead", (1512, 360, 1564, 396)),
        (3.1, "cheek", (1524, 444, 1562, 470)),
        (3.1, "neck", (1652, 502, 1688, 532)),
        (4.3, "forehead", (1302, 348, 1358, 388)),
        (4.3, "cheek", (1318, 434, 1356, 460)),
        (4.3, "neck", (1444, 490, 1470, 516)),
        (4.3, "upper arm", (1604, 670, 1654, 710)),
        (4.3, "wall", (1552, 376, 1614, 424)),
    ],
    20: [
        (0.45, "forehead", (1106, 327, 1144, 347)),
        (0.45, "cheek", (1116, 369, 1140, 385)),
        (1.15, "forehead", (1092, 318, 1124, 336)),
        (1.15, "cheek", (1082, 350, 1106, 366)),
    ],
    22: [(0.8, "neck", (1694, 150, 1732, 172)), (0.8, "upper arm", (1654, 468, 1734, 536))],
    24: [
        (0.6, "forehead", (972, 220, 1072, 300)),
        (0.6, "cheek", (906, 432, 988, 500)),
        (2.5, "forehead", (872, 190, 968, 264)),
        (2.5, "cheek", (790, 374, 854, 420)),
        (4.6, "forehead", (810, 192, 934, 254)),
        (4.6, "cheek", (892, 384, 964, 442)),
    ],
    6: [(12, "arm outdoors", (854, 537, 882, 553))],
    7: [(9.5, "arm outdoors", (964, 86, 992, 142))],
    10: [(2, "distant forehead", (1196, 382, 1210, 392))],
    21: [(3, "distant forehead", (798, 74, 830, 88))],
    25: [(1.7, "distant forehead", (386, 576, 430, 596))],
    26: [(1, "distant forehead", (1252, 292, 1268, 300))],
}


def elapsed(clock, zero):
    return (clock - zero + 43200) % 86400 - 43200


def load(folder, control):
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    anchor = cabin.find_shot(log, cabin.FIRST_SHOT)
    expected = "; capture off," if control else "; capture on,"
    if (
        not anchor
        or expected not in log
        or check_place.CRASH in log
        or "Frame capture step written: sweep (" not in log
    ):
        raise ValueError(f"Incomplete opening or wrong lighting in {folder}")
    number, zero = anchor
    starts = [elapsed(film.seconds_of(line[:12]), zero) for line in log.splitlines() if cabin.CUT in line]
    cuts = dict(enumerate(starts, 15 - number))
    meta, raw, size, times = film.load(folder, "sweep")
    if (
        meta["crop"] != [0, 0, 3840, 2160]
        or meta["scale"] != 2
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["frames"] != len(times)
        or size != 1920 * 1080 * 4
        or Path(raw).stat().st_size != len(times) * size
    ):
        raise ValueError(f"Expected complete half-size 4K HDR sweep in {folder}")
    t = np.array([elapsed(film.seconds_of(clock), zero) for _, clock in times])
    if 27 not in cuts or t[0] > cuts[6] + 11.8 or t[-1] < cuts[26] + 1.1 or np.any(np.diff(t) <= 0):
        raise ValueError("Missing cabin shots or invalid capture clock")
    return np.memmap(raw, np.uint32, "r", shape=(len(t), 1080, 1920)), t, cuts


def patch(shot, cut, offset, box):
    raw, times, cuts = shot
    t = times - cuts[cut]
    i = int(np.argmin(abs(t - offset)))
    if abs(t[i] - offset) > 0.11 or t[i] < 0 or times[i] >= cuts[cut + 1]:
        raise ValueError(f"Missed pose at cut {cut} +{offset:.2f}s")
    rgb = read_rgb(raw[i], box)
    red, _, blue = np.median(rgb, axis=(0, 1))
    lum = np.median(luminance(rgb))
    return float(t[i]), float(blue / max(red, 1e-6)), float(lum)


def read_rgb(frame, box):
    x, y, r, b = box
    tile = np.ascontiguousarray(frame[y:b, x:r])
    return frame_capture.decode_frame_to_scrgb(tile, r - x, b - y, 24, "hdr10_pq")


def luminance(rgb):
    return (rgb @ np.array([0.2126, 0.7152, 0.0722], np.float32)) * 80


def turn(shot):
    # The exposed upper arm stays framed throughout cut 16. Do not require a particular pose.
    raw, times, cuts = shot
    frames = np.flatnonzero((times >= cuts[16]) & (times < cuts[17]))
    offsets = times[frames] - cuts[16]
    if len(offsets) < 8 or offsets[0] > 0.25 or offsets[-1] < 2.2:
        raise ValueError("Insufficient coverage of the turn")
    values = [patch(shot, 16, offset, (1424, 370, 1444, 396))[1] for offset in offsets]
    contrast = []
    for i in frames:
        light = luminance(read_rgb(raw[i], (1404, 361, 1518, 469)))
        low, high = np.percentile(light, [10, 90])
        contrast.append(high / max(low, 1e-6))
    return len(values), np.percentile(values, [10, 50, 90]), np.median(contrast)


def compare(folder, game_folder):
    pt = load(folder, False)
    original = load(game_folder, True)
    print("Cut and patch                  PT (+s, B/R, nits)       Game (+s, B/R, nits)")
    for cut, poses in sorted(PATCHES.items()):
        for offset, label, box in sorted(poses):
            a = patch(pt, cut, offset, box)
            b = patch(original, cut, offset, box)
            print(
                f"{cut:2d} {label:24s}  {a[0]:5.2f} {a[1]:5.2f} {a[2]:6.2f}       {b[0]:5.2f} {b[1]:5.2f} {b[2]:6.2f}"
            )

    for name, capture in [("PT", pt), ("game", original)]:
        count, values, contrast = turn(capture)
        print(f"Turn, upper arm, {name} over {count} frames, B/R p10, median, p90", values.round(2))
        print(f"  Tattoo contrast, median p90/p10 {contrast:.2f}x")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--replay", choices=["game", "pt"])
    action.add_argument("--compare", type=Path, metavar="GAME_FOLDER")
    args = parser.parse_args()
    if args.replay:
        sys.exit(0 if replay(args.folder.resolve(), args.replay == "game") else 1)
    compare(args.folder, args.compare)
