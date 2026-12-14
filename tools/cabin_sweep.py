"""Capture the Chapter 12 opening continuously for cross-shot comparisons (shared analysis Python)."""

import argparse
import re
import subprocess
import sys
from pathlib import Path

import check_cabin as cabin
import check_place
import film
import frame_capture
import game
import installed_ini
import numpy as np

STREAM_GROUP = "356869a438b3cbf8"


def river_log(log):
    """Return reports from cut 19 onward, only once we have ten windows past cut 27."""
    anchor = cabin.find_shot(log, cabin.FIRST_SHOT)
    if not anchor:
        return ""
    # The matched cut is 14, one-based. The title can contribute an extra cut.
    number = anchor[0]
    cuts = [m.start() for m in re.finditer(re.escape(cabin.CUT), log)]
    last = number - 1 + (27 - 14)
    if len(cuts) <= last or log.count(check_place.WINDOW, cuts[last]) < 10:
        return ""
    return log[cuts[number - 1 + (19 - 14)] :]


def replay(folder, control, flashes=False, streaming=False):
    if streaming and (control or installed_ini.value(installed_ini.RAY_TRACING, "GpuCrashReport") != "1"):
        raise ValueError("Streaming replay needs path tracing and GpuCrashReport=1")
    flashes = flashes or streaming
    save = cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not save.is_file() or installed_ini.value(installed_ini.RAY_TRACING, "CaptureKey") != "220":
        raise ValueError("Expected the Chapter 12 test save and CaptureKey=220")
    enabled = "0" if control else "1"
    settings = {
        "CaptureSequence": f"sweep:{2400 if streaming else 790}:1:scale={8 if streaming else 5},every=1"
        if flashes
        else f"sweep:1140:1:scale=2,every={10 if control else 5}",
        "DumpFolder": str(folder),
        "Capture": enabled,
        "Enabled": enabled,
        "PathTraced": "1",
        "LogSeconds": "1",
    }

    def record(started):
        initial = game.log_since(started)
        if ("; capture off," if control else "; capture on,") not in initial:
            return False
        if flashes and not game.wait_for(
            started,
            lambda s: check_place.CRASH in s or cabin.find_shot(s, cabin.FIRST_SHOT[:-1]) is not None,
            130,
            "one cut before the cabin",
        ):
            return False
        if check_place.CRASH in game.log_since(started) or not game.tap(220, False, 0):
            return False
        done = "Frame capture step written: sweep ("
        if not game.wait_for(
            started,
            lambda s: any(key in s for key in (done, "Frame capture cancelled", check_place.CRASH)),
            190,
            "opening sweep",
        ):
            return False
        if done not in game.log_since(started):
            print("No complete recording. Check the session log for cancellation or a GPU report.")
            return False
        if streaming:
            if not game.wait_for(
                started,
                lambda s: check_place.CRASH in s or "Frame capture cancelled" in s or bool(river_log(s)),
                100,
                "river after the cabin",
            ):
                return False
            river = river_log(game.log_since(started))
            if not river or not check_place.full_decode(river, STREAM_GROUP):
                return False
        log = game.log_since(started)
        return done in log and check_place.CRASH not in log and (control or check_place.healthy(log, len(initial)))

    if not check_place.replay(folder, save, record, settings):
        return False
    if flashes:
        return check_flashes(folder, require_river=streaming)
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
        (0.55, "forehead", (1106, 327, 1144, 347)),
        (0.55, "cheek", (1116, 369, 1140, 385)),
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


def load(folder, control, flashes=False):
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
    # Keep every present. The longer flight can exhaust the disk writer's queue at 768x432.
    scale = 8 if flashes and meta["scale"] == 8 else 5 if flashes else 2
    w, h = 3840 // scale, 2160 // scale
    if (
        meta["crop"] != [0, 0, 3840, 2160]
        or meta["scale"] != scale
        or (flashes and meta["every"] != 1)
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["frames"] != len(times)
        or size != w * h * 4
        or Path(raw).stat().st_size != len(times) * size
    ):
        raise ValueError(f"Expected a complete 4K HDR sweep at 1/{scale} in {folder}")
    t = np.array([elapsed(film.seconds_of(clock), zero) for _, clock in times])
    if not len(t) or np.any(np.diff(t) <= 0):
        raise ValueError("Invalid capture clock")
    if flashes:
        if 19 not in cuts or t[0] >= cuts[14] or t[-1] < cuts[19]:
            raise ValueError("Need every present from before cut 14 through the start of cut 19")
    elif 27 not in cuts or t[0] > cuts[6] + 11.8 or t[-1] < cuts[26] + 1.1:
        raise ValueError("Missing cabin shots or invalid capture clock")
    return np.memmap(raw, np.uint32, "r", shape=(len(t), h, w)), t, cuts


def at_pose(shot, cut, offset):
    raw, times, cuts = shot
    t = times - cuts[cut]
    i = int(np.argmin(abs(t - offset)))
    if abs(t[i] - offset) > 0.11 or t[i] < 0 or times[i] >= cuts[cut + 1]:
        raise ValueError(f"Missed pose at cut {cut} +{offset:.2f}s")
    return raw[i], float(t[i])


def patch(shot, cut, offset, box):
    frame, actual = at_pose(shot, cut, offset)
    rgb = read_rgb(frame, box)
    red, _, blue = np.median(rgb, axis=(0, 1))
    lum = np.median(luminance(rgb))
    return actual, float(blue / max(red, 1e-6)), float(lum)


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


def bright_pulses(raw, times, step=48):
    """Flag wide, short rises in the upper quartile. Supply only frames of a single shot."""
    # Sparse grid, including walls and seats outside the face crops. Compare with both
    # sides over a short interval so several consecutive bright frames count too.
    samples = np.ascontiguousarray(raw[:, step // 2 :: step, step // 2 :: step])
    count, rows, columns = samples.shape
    rgb = frame_capture.decode_frame_to_scrgb(samples, columns, count * rows, 24, "hdr10_pq")
    level = np.percentile(luminance(rgb).reshape(count, -1), 75, axis=1)
    # The previous shot is no reference for a cut. Compare its first frame to the next
    # samples in this shot alone, using a higher threshold for a one-sided comparison.
    if count >= 4 and 0 <= times[0] <= 0.06:
        hi = np.searchsorted(times, times[0] + 0.25, side="right")
        if hi >= 4:
            base = float(np.median(level[1:hi]))
            if level[0] > max(base * 3, base + 4):
                yield 0, base, level[0]
    for i in range(1, count - 1):
        lo, hi = np.searchsorted(times, (times[i] - 0.35, times[i] + 0.35))
        if lo < i and hi > i + 1:
            base = max(level[lo:i].min(), level[i + 1 : hi].min())
            if level[i] > max(base * 2, base + 2):
                yield i, base, level[i]


def check_pulses(name, shot, shots=range(14, 27), step=48):
    raw, times, cuts = shot
    ok = True
    for cut in shots:
        start, end = np.searchsorted(times, (cuts[cut], cuts[cut + 1]))
        if end - start < 3:
            ok = False
            print(f"{name} cut {cut} has too few frames to check for flashes")
            continue
        relative = times[start:end] - cuts[cut]
        for i, base, peak in bright_pulses(raw[start:end], relative, step):
            ok = False
            print(f"{name} cut {cut} +{relative[i]:.3f}s possible flash, p75 {base:.1f} to {peak:.1f} nits")
    return ok


def check_flashes(folder, require_river=False):
    shot = load(folder, False, flashes=True)
    _, times, cuts = shot
    # A longer streaming replay also covers the close-ups and transitions after the short check.
    stop = 19
    while stop < 27 and stop + 1 in cuts and cuts[stop + 1] <= times[-1]:
        stop += 1
    if require_river and stop < 27:
        print(f"Streaming replay ended at cut {stop}, need cut 27 to judge the late transitions")
        return False
    start, end = np.searchsorted(times, (cuts[14], cuts[stop]))
    ok = check_pulses("PT", shot, range(14, stop), step=9)
    print(f"Cabin cuts 14–{stop - 1}, {end - start} consecutive frames, broad flashes: {'PASS' if ok else 'FAIL'}")
    return ok


def preview(path, captures):
    """Review every measured angle with the same SDR mapping. Numbers come from the HDR frames."""
    import cv2

    if path.exists():
        raise FileExistsError(path)
    width = len(captures) * 640
    command = [
        "ffmpeg",
        "-loglevel",
        "error",
        "-n",
        "-f",
        "rawvideo",
        "-s",
        f"{width}x408",
        "-pix_fmt",
        "rgb24",
        "-r",
        "8",
        "-i",
        "pipe:0",
        "-c:v",
        "libx264",
        "-threads",
        "4",
        "-preset",
        "veryfast",
        "-crf",
        "12",
        "-pix_fmt",
        "yuv420p",
        str(path),
    ]
    with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
        assert encoder.stdin is not None
        for cut, poses in sorted(PATCHES.items()):
            # Fixed crop around all measured points in the shot. Leave room either side
            # of each gesture, staying inside the part covered by every recording.
            boxes = np.array([box for _, _, box in poses])
            centre = (boxes[:, :2].min(0) + boxes[:, 2:].max(0)) // 2
            x, y = np.clip(centre - [640, 360], [0, 0], [640, 360])
            offsets = [t for t, _, _ in poses]
            start = max(0.12, min(offsets) - 0.65, *(times[0] - cuts[cut] for _, (_, times, cuts) in captures))
            end = min(
                max(offsets) + 0.65,
                *(min(cuts[cut + 1] - 0.1, times[-1]) - cuts[cut] for _, (_, times, cuts) in captures),
            )
            if end <= start:
                raise ValueError(f"No common interval at cut {cut}")
            for offset in np.arange(start, end, 0.125):
                row = np.zeros((408, width, 3), np.uint8)
                for col, (name, shot) in enumerate(captures):
                    raw, actual = at_pose(shot, cut, offset)
                    tile = np.ascontiguousarray(raw[y : y + 720 : 2, x : x + 1280 : 2])
                    rgb = frame_capture.decode_frame_to_scrgb(tile, 640, 360, 24, "hdr10_pq")
                    left = col * 640
                    row[48:, left : left + 640] = frame_capture.to_sdr(rgb)
                    label = f"{name}     Cut {cut}    +{actual:.2f}s"
                    cv2.putText(
                        row, label, (left + 14, 32), cv2.FONT_HERSHEY_SIMPLEX, 0.75, (245, 245, 245), 1, cv2.LINE_AA
                    )
                encoder.stdin.write(row.tobytes())
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError("Could not encode the comparison")


def compare(folder, game_folder, previous=None, video=None):
    captures = [("Previous PT", load(previous, False))] if previous else []
    captures.extend([("Updated PT" if previous else "PT", load(folder, False)), ("Game", load(game_folder, True))])
    print("Cut and patch".ljust(28), "  ".join(f"{name} (+s, B/R, nits)".ljust(26) for name, _ in captures))
    for cut, poses in sorted(PATCHES.items()):
        for offset, label, box in sorted(poses):
            values = [patch(shot, cut, offset, box) for _, shot in captures]
            print(
                f"{cut:2d} {label:24s} ",
                "  ".join(f"{t:5.2f} {ratio:5.2f} {nits:6.2f}".ljust(26) for t, ratio, nits in values),
            )

    for name, capture in captures:
        count, values, contrast = turn(capture)
        print(f"Turn, upper arm, {name} over {count} frames, B/R p10, median, p90", values.round(2))
        print(f"  Tattoo contrast, median p90/p10 {contrast:.2f}x")
    for name, capture in captures:
        check_pulses(name, capture)
    if video:
        preview(video, captures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--replay", choices=["game", "pt", "flashes", "streaming"])
    action.add_argument("--check-flashes", action="store_true", help="recheck an every-frame flash replay")
    action.add_argument("--compare", type=Path, metavar="GAME_FOLDER")
    parser.add_argument("--previous", type=Path, help="add an earlier PT sweep to the comparison")
    parser.add_argument("--video", type=Path, help="write a labelled SDR comparison to a new MP4 file")
    args = parser.parse_args()
    if not args.compare and (args.previous or args.video):
        parser.error("--previous and --video require --compare")
    if args.check_flashes:
        sys.exit(0 if check_flashes(args.folder) else 1)
    if args.replay:
        ok = replay(
            args.folder.resolve(),
            args.replay == "game",
            flashes=args.replay == "flashes",
            streaming=args.replay == "streaming",
        )
        sys.exit(0 if ok else 1)
    compare(args.folder, args.compare, args.previous, args.video)
