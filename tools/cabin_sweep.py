"""Capture the Chapter 12 opening continuously for cross-shot comparisons (shared analysis Python)."""

import argparse
import re
import subprocess
import sys
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import check_cabin as cabin
import check_place
import film
import frame_capture
import game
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


def river_ready(log):
    """Judge the actual river geometry separately from saturating the dispatch."""
    tail = river_log(log)
    if not tail:
        print("Missing the river after cut 26")
        return False
    decodes = re.findall(
        rf"Decode match {STREAM_GROUP} at present (\d+), base element \d+, request #(\d+) of (\d+), "
        r"entries (\d+) grid (\d+)x(\d+), stored (\d+) stale (\d+)\.",
        tail,
    )
    prefabs = re.findall(rf"Group {STREAM_GROUP}: (\d+) of (\d+) prefabs have a BLAS", tail)
    if not decodes or not prefabs:
        print(f"Missing decoded base geometry or prefab builds for {STREAM_GROUP}")
        return False
    for row in decodes:
        frame, slot, count, entries, width, height, stored, stale = map(int, row)
        print(f"River at {frame}, request #{slot} of {count}, {entries} entries, {stored} triangles, {stale} stale")
        rows = (entries + 65534) // 65535
        if not (0 <= slot < count <= 32 and rows and height == rows and width == (entries + rows - 1) // rows):
            return False
        if not stored or stale:
            return False
    ready, expected = map(int, prefabs[-1])
    print(f"River prefabs with acceleration structures {ready}/{expected}")
    return expected > 0 and ready == expected


def lighting_settings(mode, quality=False):
    """Deterministic control, default, four RT effects, or the joint PT integrator."""
    if mode not in ("game", "default", "rt", "pt") or (mode == "game" and quality):
        raise ValueError(f"Invalid lighting profile {mode} (quality={quality})")
    enabled = "0" if mode == "game" else "1"
    extra = "1" if mode == "rt" else "0"
    high = "1" if quality else "0"
    return {
        "GpuCrashReport": "1",
        "Capture": enabled,
        "Enabled": enabled,
        "LightingMode": "2" if mode == "pt" else "1",
        "RtGi": extra,
        "RtReflections": extra,
        "RtWater": "0",
        "BouncedLight": "1.00",
        "SunShadows": "1",
        "LocalShadows": "1",
        "RtAo": "1",
        "AoRadius": "90",
        "AoStrength": "0.80",
        "GiQuality": high,
        "ReflectionQuality": high,
        "ShadowQuality": high,
        "AoQuality": high,
        "PathQuality": high,
        "LogSeconds": "1",
    }


def replay(
    folder,
    control,
    flashes=False,
    streaming=False,
    *,
    rt=False,
    quality=False,
    compact=False,
    full_batch=False,
    approach=False,
    capture_test=0,
):
    if control and (rt or quality or streaming):
        raise ValueError("Choose game lighting or traced lighting")
    if approach and not streaming:
        raise ValueError("The approach needs a streaming replay")
    flashes = flashes or streaming
    # Cover the load transition, approach to the plane and cabin. Faster
    # profiles produce more presents before the same river shot.
    flash_frames = (6450 if quality else 7650) if approach else 3000 if streaming else 1250
    save = cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not save.is_file():
        raise ValueError(f"Missing {save}")
    settings = lighting_settings("game" if control else "rt" if rt else "pt", quality)
    settings.update(
        CaptureKey="220",
        CaptureSequence=f"sweep:{flash_frames}:1:scale=8,every=1"
        if flashes
        else f"sweep:{1250 if control else 1030}:1:scale=2,every={9 if control else 5}",
        DumpFolder=str(folder),
    )

    if compact and not flashes:
        # Keep the last cut and closely spaced samples through the turn at both
        # rendering rates. The heavier preset needs fewer presents per sample.
        frames = 1580 if control else 1780 if quality else 1750
        interval = 7 if control else 3 if quality else 4
        settings["CaptureSequence"] = f"sweep:{frames}:1:scale=4,every={interval}"

    if capture_test:
        if control or flashes or not 0 <= capture_test <= 65535:
            raise ValueError("capture_test must be a 16-bit capture setting on a traced sweep")
        settings["CaptureSequence"] += f",capture_test={capture_test}"
        print(f"Capture control capture_test={capture_test}", flush=True)

    def record(started):
        initial = game.log_since(started)
        if ("; capture off," if control else "; capture on,") not in initial:
            return False
        if (
            flashes
            and not approach
            and not game.wait_for(
                started,
                lambda s: check_place.CRASH in s or cabin.find_shot(s, cabin.FIRST_SHOT[:-1]) is not None,
                130,
                "one cut before the cabin",
            )
        ):
            return False
        if check_place.CRASH in game.log_since(started) or not game.tap(220, False, 0):
            return False
        done = "Frame capture step written: sweep ("
        if not game.wait_for(
            started,
            lambda s: any(key in s for key in (done, "Frame capture cancelled", check_place.CRASH)),
            260 if approach else 190,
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
            recorded = game.log_since(started)
            if not river_ready(recorded):
                return False
            if full_batch and not check_place.full_decode(river_log(recorded), STREAM_GROUP):
                return False
        log = game.log_since(started)
        return done in log and check_place.CRASH not in log and (control or check_place.healthy(log, len(initial)))

    if not check_place.replay(folder, save, record, settings, record_load=approach):
        return False
    if flashes:
        return check_flashes(folder, require_river=streaming, mode="RT" if rt else "PT", approach=approach)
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


def capture_times(times, frequency, zero):
    # The cut log uses local milliseconds, which can tie on adjacent presents.
    # Keep them in the same cut and verify frame order with the performance counter.
    if not times or frequency <= 0:
        raise ValueError("Missing capture clock")
    ticks = np.array([qpc for qpc, _ in times], dtype=np.int64)
    wall = np.array([elapsed(film.seconds_of(clock), zero) for _, clock in times])
    if np.any(np.diff(ticks) <= 0) or np.any(np.diff(wall) < 0):
        raise ValueError("Invalid capture clock")
    offsets = wall - (ticks - ticks[0]) / frequency
    if np.max(np.abs(offsets - np.median(offsets))) > 0.005:
        raise ValueError("Capture clock drifted from the cut log")
    return wall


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
    if flashes:
        scale = 8 if meta["scale"] == 8 else 5
    else:
        scale = 4 if meta["scale"] == 4 else 2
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
    t = capture_times(times, meta["qpc_frequency"], zero)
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
    # PATCHES are specified in half-resolution coordinates. A compact replay
    # decimates on the same grid, with no interpolation across material edges.
    x, y, r, b = box
    if frame.shape == (540, 960):
        x, y, r, b = ((v + 1) // 2 for v in box)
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


def first_step(raw, times):
    """Check abrupt brightening or dimming across the same surfaces immediately after a cut.

    A doubled lamp can last for one rendered frame without tripling the
    upper quartile. Measure the signed step across the middle of the image.
    Ignore black fades and compare only within a new, densely sampled shot.
    """
    if len(raw) < 3 or not 0 <= times[0] <= 0.015 or times[2] - times[0] > 0.1:
        return None
    _, h, w = raw.shape
    side = max(1, h // 27)
    # Square patches reduce noise, grain and sensitivity to small changes in pose.
    ny, nx = h // side, w // side
    frames = np.ascontiguousarray(raw[:3, : ny * side, : nx * side])
    rgb = frame_capture.decode_frame_to_scrgb(frames, nx * side, 3 * ny * side, 24, "hdr10_pq")
    y = luminance(rgb).reshape(3, ny, side, nx, side).mean(axis=(2, 4))
    y = y[:, ny // 10 : ny - ny // 10, nx // 10 : nx - nx // 10].reshape(3, -1)
    lit = np.min(y, axis=0) > 0.25
    if np.count_nonzero(lit) < y.shape[1] / 3:
        return None
    start, following = np.median(-np.diff(np.log2(y[:, lit] + 0.05), axis=0), axis=1)
    return float(start), float(following)


def check_pulses(name, shot, shots=range(14, 27), step=48, consecutive=False):
    raw, times, cuts = shot
    ok = True
    for cut in shots:
        start, end = np.searchsorted(times, (cuts[cut], cuts[cut + 1]))
        if end - start < 3:
            ok = False
            print(f"{name} cut {cut} has too few frames to check for flashes")
            continue
        relative = times[start:end] - cuts[cut]
        if consecutive:
            levels = first_step(raw[start:end], relative)
            if levels is not None and abs(levels[0]) > 0.25 and abs(levels[1]) <= 0.10:
                print(f"{name} cut {cut} first frame {levels[0]:+.2f} stops, following frame {levels[1]:+.2f}")
                ok = False
        for i, base, peak in bright_pulses(raw[start:end], relative, step):
            ok = False
            print(f"{name} cut {cut} +{relative[i]:.3f}s possible flash, p75 {base:.1f} to {peak:.1f} nits")
    return ok


def check_flashes(folder, require_river=False, *, mode="PT", approach=False):
    shot = load(folder, False, flashes=True)
    _, times, cuts = shot
    # A longer streaming replay also covers the close-ups and transitions after the short check.
    stop = 19
    while stop < 27 and stop + 1 in cuts and cuts[stop + 1] <= times[-1]:
        stop += 1
    if require_river and stop < 27:
        print(f"Streaming replay ended at cut {stop}, need cut 27 to judge the late transitions")
        return False
    first = 4 if approach else 14
    if approach and (first not in cuts or times[0] >= cuts[first]):
        print(f"{mode} needs a recording from before cut {first}")
        return False
    start, end = np.searchsorted(times, (cuts[first], cuts[stop]))
    ok = check_pulses(mode, shot, range(first, stop), step=9, consecutive=True)
    print(
        f"{mode} flight cuts {first}–{stop - 1}, {end - start} consecutive frames, "
        f"broad flashes: {'PASS' if ok else 'FAIL'}"
    )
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
                    if raw.shape == (540, 960):
                        tile = np.ascontiguousarray(raw[y // 2 : y // 2 + 360, x // 2 : x // 2 + 640])
                    else:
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


def label(folder):
    """Use the selected renderer in the log. Older sweeps only recorded PT."""
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    match = re.search(r"; (Ray tracing, GI |Path tracing, )(Performance|Quality),", log)
    if match:
        mode = "RT" if match[1].startswith("Ray") else "PT"
        return f"{mode} {match[2]}"
    return "PT"


def aligned(shot, cut, offset, box, reference=None):
    """Find the pose on a common 960x540 grid. Never match across a cut."""
    import cv2

    x, y, right, bottom = ((v + 1) // 2 for v in box)
    margin, search = 19, 16
    raw, times, cuts = shot
    start = cuts[cut]
    if reference is None:
        indices = [int(np.argmin(abs(times - start - offset)))]
        if not start <= times[indices[0]] < cuts[cut + 1] or abs(times[indices[0]] - start - offset) > 0.11:
            raise ValueError(f"Missing control pose at cut {cut} +{offset}")
    else:
        offset = reference[0]
        indices = np.flatnonzero((abs(times - start - offset) < 0.14) & (times >= start) & (times < cuts[cut + 1]))
    pad = margin + (0 if reference is None else search)
    if x < pad or y < pad or right + pad > 960 or bottom + pad > 540:
        raise ValueError(f"Pose {box} is too close to the frame edge")
    best = None
    for i in indices:
        frame = raw[i] if raw[i].shape == (540, 960) else raw[i, ::2, ::2]
        region = np.ascontiguousarray(frame[y - pad : bottom + pad, x - pad : right + pad])
        h, w = region.shape
        rgb = frame_capture.decode_frame_to_scrgb(region, w, h, 24, "hdr10_pq")
        brightness = luminance(rgb)
        pattern = np.log(0.35 + np.maximum(brightness, 0))
        actual = float(times[i] - start)
        if reference is None:
            if np.std(pattern) < 1e-5:
                raise ValueError(f"Featureless control at cut {cut} +{offset}")
            match, dx, dy = 1.0, 0, 0
        else:
            correlation = cv2.matchTemplate(pattern, reference[3], cv2.TM_CCOEFF_NORMED)
            _, match, _, (dx, dy) = cv2.minMaxLoc(correlation)
            dx, dy = dx - search, dy - search
        score = match - 0.09 * abs(actual - offset)
        if best is None or score > best[0]:
            level = np.median(brightness[pad + dy : pad + dy + bottom - y, pad + dx : pad + dx + right - x])
            best = (score, (actual, match, float(level), pattern))
    return best[1] if best else None


def pose_summary(captures):
    """Compare each run with the last (control) for patches large enough to track."""
    control = captures[-1][1]
    for name, shot in captures[:-1]:
        ratios = []
        for cut, poses in PATCHES.items():
            for offset, key, box in poses:
                if "distant" in key:
                    continue
                ref = aligned(control, cut, offset, box)
                if ref is None:
                    print(f"  No control near cut {cut} +{offset}, {key}")
                    continue
                pose = aligned(shot, cut, offset, box, ref)
                if pose is not None and pose[1] > 0.86 and ref[2] > 0:
                    ratios.append(pose[2] / ref[2])
                else:
                    print(f"  Skipped poor match for {name} at cut {cut} +{offset}, {key}")
        if not ratios:
            raise ValueError(f"No reliable matches for {name}")
        print(
            f"Matched brightness, {name} / game ({len(ratios)} patches), p10, median, p90",
            np.percentile(ratios, [10, 50, 90]).round(3),
        )


def compare(folder, game_folder, previous=None, video=None, match=False):
    captures = [("Previous " + label(previous), load(previous, False))] if previous else []
    captures.extend([(label(folder), load(folder, False)), ("Game", load(game_folder, True))])
    print("Cut and patch".ljust(28), "  ".join(f"{name} (+s, B/R, nits)".ljust(26) for name, _ in captures))
    for cut, poses in sorted(PATCHES.items()):
        for offset, patch_name, box in sorted(poses):
            values = [patch(shot, cut, offset, box) for _, shot in captures]
            print(
                f"{cut:2d} {patch_name:24s} ",
                "  ".join(f"{t:5.2f} {ratio:5.2f} {nits:6.2f}".ljust(26) for t, ratio, nits in values),
            )

    for name, capture in captures:
        count, values, contrast = turn(capture)
        print(f"Turn, upper arm, {name} over {count} frames, B/R p10, median, p90", values.round(2))
        print(f"  Tattoo contrast, median p90/p10 {contrast:.2f}x")
    for name, capture in captures:
        check_pulses(name, capture)
    if match:
        pose_summary(captures)
    if video:
        preview(video, captures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--replay", choices=["game", "rt", "pt", "flashes", "rt-flashes", "streaming", "rt-streaming"])
    parser.add_argument("--quality", action="store_true", help="use Quality for the replay")
    parser.add_argument("--approach", action="store_true", help="include loading and the approach in a streaming run")
    parser.add_argument("--full-batch", action="store_true", help="also require a full batch in the river stress test")
    action.add_argument("--check-streaming", action="store_true", help="recheck the river and every cabin frame")
    parser.add_argument("--compact", action="store_true", help="960x540 film to reduce disk traffic")
    parser.add_argument(
        "--capture-test", type=int, default=0, help="apply a capture_test comparison during an RT or PT sweep"
    )
    action.add_argument("--check-flashes", action="store_true", help="recheck an every-frame flash replay")
    action.add_argument("--compare", type=Path, metavar="GAME_FOLDER")
    parser.add_argument("--previous", type=Path, help="add an earlier RT or PT sweep to the comparison")
    parser.add_argument("--match", action="store_true", help="track poses at each cut and compare matched brightness")
    parser.add_argument("--video", type=Path, help="write a labelled SDR comparison to a new MP4 file")
    args = parser.parse_args()
    if not args.compare and (args.previous or args.video or args.match):
        parser.error("--previous, --video and --match require --compare")
    if args.compact and args.replay not in ("game", "rt", "pt"):
        parser.error("--compact requires a game, rt or pt replay")
    if args.quality and (not args.replay or args.replay == "game"):
        parser.error("--quality requires a traced replay")
    if args.capture_test and (args.replay not in ("rt", "pt") or not 0 <= args.capture_test <= 65535):
        parser.error("--capture-test requires an rt or pt replay and a value in 0..65535")
    if args.approach and not (args.check_streaming or (args.replay and args.replay.endswith("streaming"))):
        parser.error("--approach requires a streaming replay or --check-streaming")
    if args.full_batch and not (args.check_streaming or (args.replay and args.replay.endswith("streaming"))):
        parser.error("--full-batch requires a streaming replay or --check-streaming")
    if args.check_streaming:
        text = (args.folder / "ReShade.log").read_text(encoding="utf-8")
        ok = river_ready(text) and check_place.healthy(text, 0)
        if args.full_batch:
            ok &= check_place.full_decode(river_log(text), STREAM_GROUP)
        ok &= check_flashes(args.folder, require_river=True, mode=label(args.folder), approach=args.approach)
        sys.exit(0 if ok else 1)
    if args.check_flashes:
        sys.exit(0 if check_flashes(args.folder, mode=label(args.folder)) else 1)
    if args.replay:
        ok = replay(
            args.folder.resolve(),
            args.replay == "game",
            flashes=args.replay in ("flashes", "rt-flashes"),
            rt=args.replay.startswith("rt"),
            quality=args.quality,
            compact=args.compact,
            full_batch=args.full_batch,
            approach=args.approach,
            capture_test=args.capture_test,
            streaming=args.replay.endswith("streaming"),
        )
        sys.exit(0 if ok else 1)
    compare(args.folder, args.compare, args.previous, args.video, args.match)
