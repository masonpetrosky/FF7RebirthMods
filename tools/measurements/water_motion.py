"""Measure the reflection under a fixed rock while the camera turns on the Chapter 12 river.

Use the analysis Python with OpenCV. The reference route uses the local river
save, default mouse speed, 3840x2160 HDR10 and a 1920x1080 view. --replay
takes control of one fresh Steam session. Without it, only read local films.
The results include wave motion, changes in view, tracking error and DLSS.
"""

import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import cabin_sweep
import check_place
import cv2
import film
import frame_capture
import game
import numpy as np
import orbit_session
import perf_session

CROP = (2368, 535, 3840, 1263)
PREVIEW = {
    "rt": "path_traced=0,capture_test=40960",
    "rtnew": "path_traced=0,capture_test=0",
    "old": "path_traced=1,capture_test=40960",
    "new": "path_traced=1,capture_test=0",
    "detail": "path_traced=1,capture_test=8192",
    "again": "path_traced=1,capture_test=0",
    "debug": "path_traced=1,capture_test=16384",
}
OPTICS = {
    "rt": "path_traced=0,capture_test=0",
    "point": "path_traced=1,capture_test=8192",
    "filter": "path_traced=1,capture_test=0",
    "debug": "path_traced=1,capture_test=16384",
    "raw": "path_traced=1,capture_test=32768",
    "again": "path_traced=1,capture_test=0",
    "repeat": "path_traced=1,capture_test=8192",
    "rtnew": "path_traced=0,capture_test=0",
}
# Freeze only after accumulating in a stationary view. Camera motion must not teach new cells.
MATERIALS = {
    "rt": "path_traced=0,capture_test=0",
    "plain": "path_traced=1,capture_test=32768",
    "cache": "path_traced=1,capture_test=0",
    "frozen": "path_traced=1,capture_test=57344",
    "support": "path_traced=1,capture_test=49152",
    "prior": "path_traced=1,capture_test=40960",
    "again": "path_traced=1,capture_test=0",
    "repeat": "path_traced=1,capture_test=32768",
    "rtagain": "path_traced=0,capture_test=0",
}
STABILITY = {
    "rt": "path_traced=0,capture_test=0",
    "old": "path_traced=1,capture_test=8192",
    "live": "path_traced=1,capture_test=0",
    "frozen": "path_traced=1,capture_test=57344",
    "oldcoverage": "path_traced=1,capture_test=16384",
    "support": "path_traced=1,capture_test=49152",
    "projection": "path_traced=1,capture_test=40960",
    "again": "path_traced=1,capture_test=0",
    "old2": "path_traced=1,capture_test=8192",
    "frozen2": "path_traced=1,capture_test=57344",
    "rtagain": "path_traced=0,capture_test=0",
}
# A full sequence writes about 9 GB. Keep a reference in each shorter session
# so camera tracking starts from that session's own view.
STABILITY_A = {n: STABILITY[n] for n in ("rt", "old", "live", "frozen", "oldcoverage")}
STABILITY_B = {n: STABILITY[n] for n in ("rt", "support", "old2", "again", "frozen2", "projection", "rtagain")}
# Keep the coverage diagnostic short enough to repeat on a busy drive.
COVERAGE = {"rt": STABILITY["rt"], "oldcoverage0": STABILITY["oldcoverage"], "support0": STABILITY["support"]}
COMPACT = {name: STABILITY[name] for name in ("rt", "live", "frozen", "support")}
MATERIAL_RUNS = (MATERIALS, STABILITY, STABILITY_A, STABILITY_B)
LONG_TURNS = (OPTICS, *MATERIAL_RUNS, COMPACT)
TAKES = {
    "game_a": "enabled=0",
    "old": "capture_test=40960",
    "rt": "quality_mask=0",
    "pt": "path_traced=1",
    "rtq": "quality_mask=31",
    "ptq": "path_traced=1,quality_mask=32",
    "rt_debug": "capture_test=16384",
    "game_b": "enabled=0",
}
REPEAT = {
    "pt": TAKES["pt"],
    "old_pt": "path_traced=1,capture_test=40960",
    "old": TAKES["old"],
    "rt": TAKES["rt"],
    "old_again": TAKES["old"],
    "rt_again": TAKES["rt"],
    "game_a": TAKES["game_a"],
    "game_b": TAKES["game_b"],
}


def counts(name, takes):
    if takes is COVERAGE or takes is COMPACT:
        return 96, 2
    if takes in LONG_TURNS:
        return 186, 1
    if takes is PREVIEW:
        return 244, 1
    if name.startswith("game"):
        return 163, 2
    return (148 if name.endswith("q") else 174), 1


def sequence(takes):
    box = ",".join(f"{name}={x}" for name, x in zip(("x0", "y0", "x1", "y1"), CROP, strict=True))
    steps = []
    for name, settings in takes.items():
        count, interval = counts(name, takes)
        # Turn back in the next settling interval. Allow 2.5 s even in the game controls.
        settle = 340 if takes in (PREVIEW, COVERAGE, *LONG_TURNS) else 440 if interval == 2 else 258
        warm = MATERIALS["cache"] if name.startswith("frozen") else settings
        steps += [f"hold_{name}:2:{settle}:{box},{warm}", f"{name}:{count}:2:every={interval},{box},{settings}"]
    return ";".join(steps)


def turn(dx, steps):
    start = time.perf_counter()
    for i in range(steps):
        if not game.game_in_front() or perf_session.modifiers_held():
            raise RuntimeError("Lost focus or a modifier was pressed")
        orbit_session.user32.mouse_event(orbit_session.MOUSEEVENTF_MOVE, dx, 0, 0, 0)
        time.sleep(max(0, start + (i + 1) * 0.01 - time.perf_counter()))


def replay(folder, takes, addon=None):
    save = Path(__file__).resolve().parents[2] / "build/test_saves/ch12_bronco_river.sav"
    if not save.is_file():
        raise ValueError(f"Missing {save}")
    settings = cabin_sweep.lighting_settings("rt")
    if takes in (PREVIEW, COVERAGE, *LONG_TURNS):
        settings.update({"FrameLimit/DynamicFG": "0", "FrameLimit/Limit": "0"})
    settings.update(CaptureKey="220", CaptureSequence=sequence(takes), DumpFolder=str(folder.resolve()))

    def record(started):
        time.sleep(10)
        turn(-10, 70)
        time.sleep(1.2)
        pos = Path(game.LOG).stat().st_size
        if not game.tap(220, False, 0):
            return False

        def expect(marker, timeout):
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                if not game.game_in_front():
                    return False
                with open(game.LOG, "rb") as stream:
                    stream.seek(pos)
                    text = stream.read().decode(errors="replace")
                if any(s in text for s in ("Frame capture cancelled", check_place.CRASH, "sequence rejected")):
                    return False
                if marker in text:
                    return True
                time.sleep(0.04)
            print("Timed out waiting for", marker)
            return False

        total = 2 * len(takes)
        for index, name in enumerate(takes):
            if index:
                if not expect(f"step {2 * index + 1}/{total}: hold_{name} (", 25):
                    return False
                turn(3, 165)
            if not expect(f"step {2 * index + 2}/{total}: {name} (", 32):
                return False
            time.sleep(0.11)
            print(name, "turn", orbit_session.clock(), flush=True)
            turn(-3, 165)
        return expect("Capture done:", 25) and check_place.CRASH not in game.log_since(started)

    return check_place.replay(folder, save, record, settings, addon=addon)


def images(folder, name, takes=TAKES):
    meta, raw, size, times = film.load(folder, name)
    count, every = counts(name, takes)
    width, height = CROP[2] - CROP[0], CROP[3] - CROP[1]
    if (
        meta["crop"] != list(CROP)
        or (meta["width"], meta["height"]) != (width, height)
        or meta.get("scale") != 1
        or meta["frames"] != count
        or meta["every"] != every
        or len(times) != count
        or size != width * height * 4
        or Path(raw).stat().st_size != count * size
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"Expected complete 4K HDR crop for {name}")
    return np.memmap(raw, dtype="<u4", mode="r", shape=(count, height, width))


def features(frame):
    # Tracking uses contrast in one PQ channel on the rock, above the waves.
    # Measurements below it use linear light and all three channels.
    channel = (frame[123:378:2, ::2] >> 10) & 1023
    return np.clip(channel.astype(np.int16) - 140, 0, 255).astype(np.uint8)


def track(before, after, points):
    moved, good, error = cv2.calcOpticalFlowPyrLK(before, after, points, None, winSize=(17, 17), maxLevel=3)
    keep = (good.ravel() > 0) & (error.ravel() < 27)
    if keep.sum() >= 9:
        affine, inliers = cv2.estimateAffine2D(points[keep], moved[keep], ransacReprojThreshold=1.4)
        if affine is not None and inliers.sum() >= 9:
            return affine
    return None


def brightness(box):
    height, width = box.shape
    rgb = frame_capture.decode_frame_to_scrgb(np.ascontiguousarray(box), width, height, 24, "hdr10_pq")
    light = rgb @ np.array([17.008, 57.216, 5.776], np.float32)
    return np.log2(0.05 + np.maximum(0, light))


def measure(reference, frames):
    mask = np.zeros_like(reference)
    mask[42:107, 63:184] = 255
    points = cv2.goodFeaturesToTrack(reference, 150, 0.015, 3, mask=mask)
    if points is None or len(points) < 9:
        raise ValueError("No textured rock in the reference frame")
    previous = features(frames[0])
    motion = track(reference, previous, points)
    rows = []
    for i, frame in enumerate(frames):
        if motion is None:
            break
        current = features(frame)
        warp = track(previous, current, cv2.transform(points, motion))
        if warp is None:
            break
        motion = (np.vstack([warp, [0, 0, 1]]) @ np.vstack([motion, [0, 0, 1]]))[:2]
        previous = current
        x, y = np.round((motion @ [131, 82, 1]) * 2 + [0, 123]).astype(int)
        y += 150
        width = round(77 * motion[0, 0])
        if width < 45 or x + width >= frame.shape[1] or x < width or y < 53 or y + 53 >= frame.shape[0]:
            break
        stops = brightness(frame[y - 53 : y + 53, x - width : x + width])
        rows.append([i, int(x), int(y), float(stops.mean()), float(stops.std())])
    return rows


def matched_steps(positions, levels):
    """Resample the compact cliff turn at fixed screen distances. Never bridge a lost track."""
    grid = np.arange(640, 1161, 20)
    if (
        len(positions) < 2
        or len(positions) != len(levels)
        or not np.isfinite([positions, levels]).all()
        or positions[0] > grid[0]
        or positions[-1] < grid[-1]
        or np.any(np.diff(positions) <= 0)
        or np.any(np.diff(positions) > 20)
    ):
        raise ValueError("incomplete or undersampled cliff turn")
    return np.abs(np.diff(np.interp(grid, positions, levels)))


def report_cliff(rows, frames, compact=False):
    # Follow the second patch that flashed to the left of the rock in the first preview.
    vals = []
    positions, levels = [], []
    for i, x, y, *_ in rows:
        if 590 < x < 1200 and y >= 82:
            value = brightness(frames[i, y - 82 : y + 4, x - 572 : x - 394]).mean()
            positions.append(x)
            levels.append(value)
            if 625 < x < 1170:
                vals.append((i, value))
    samples = np.asarray(vals)
    if len(vals) < 6 or np.any(np.diff(samples[:, 0]) != 1):
        raise ValueError("Missing frames in cliff patch")
    jumps = np.abs(np.diff(samples[:, 1]))
    print(
        f"    cliff {len(vals)} frames, p95 {np.percentile(jumps, 95):.4f} stop, "
        f"largest {jumps.max():.4f} after frame {int(samples[jumps.argmax(), 0])}"
    )
    if compact:
        steps = matched_steps(positions, levels)
        print(f"    cliff per 20 pixels, p95 {np.percentile(steps, 95):.4f} stop, largest {steps.max():.4f}")


def report(rows):
    a = np.asarray(rows)
    if len(a) < 20 or not np.isfinite(a).all() or a[0, 1] >= 365 or a[-1, 1] < 1310:
        raise ValueError("Could not follow the rock through the edge of the picture")
    for label, left, right in (("interior", 365, 1160), ("edge", 1160, 1472)):
        region = a[(a[:, 1] >= left) & (a[:, 1] < right)]
        if len(region) < 6 or np.any(np.diff(region[:, 0]) != 1):
            raise ValueError(f"Missing frames in {label}")
        jumps = np.abs(np.diff(region[:, 3]))
        print(
            f"{label:>9} {len(region)} frames, {2 ** region[:, 3].mean():.2f} nits, "
            f"p95 {np.percentile(jumps, 95):.4f} stop, largest {jumps.max():.4f} "
            f"after frame {int(region[jumps.argmax(), 0])}"
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--replay", action="store_true", help="start a new Steam session and capture the route")
    parser.add_argument("--addon", type=Path, help="temporarily install this build for --replay")
    order = parser.add_mutually_exclusive_group()
    order.add_argument("--repeat", action="store_true", help="use the interleaved comparison with PT control")
    order.add_argument(
        "--preview", action="store_true", help="replay the early water preview order (historical labels)"
    )
    order.add_argument("--optics", action="store_true", help="replay the optics preview order (historical labels)")
    order.add_argument(
        "--materials", action="store_true", help="compare ray hits with local materials, frozen and live"
    )
    order.add_argument(
        "--stability",
        nargs="?",
        choices=("all", "a", "b", "coverage", "compact"),
        const="all",
        help="repeat previous, protected and frozen turns, or sample every second present with compact or coverage",
    )
    args = parser.parse_args()
    if args.addon and not args.replay:
        parser.error("--addon requires --replay")
    takes = TAKES
    if args.stability:
        takes = {"all": STABILITY, "a": STABILITY_A, "b": STABILITY_B, "coverage": COVERAGE, "compact": COMPACT}[
            args.stability
        ]
    elif args.materials:
        takes = MATERIALS
    elif args.optics:
        takes = OPTICS
    elif args.preview:
        takes = PREVIEW
    elif args.repeat:
        takes = REPEAT
    if args.replay and not replay(args.folder, takes, args.addon):
        return 1
    cv2.setNumThreads(1)
    reference = features(images(args.folder, "rt", takes)[5])
    results = {}
    for name in takes:
        print(name)
        frames = images(args.folder, name, takes)
        results[name] = measure(reference, frames)
        report(results[name])
        if takes in (PREVIEW, COVERAGE, *LONG_TURNS):
            report_cliff(results[name], frames, takes is COMPACT)
    (args.folder / "reflection-motion.json").write_text(json.dumps(results), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
