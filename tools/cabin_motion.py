"""Chapter 12 cut 20. Report short bright pulses and the area of bright metal in 4K HDR captures.

With the shared analysis Python, run tools/cabin_motion.py FOLDER [--replay pt|rt|game|terms|dark|glossy] [--quality].
See RayTracing/docs/recon.md for the controls and the limits of the measurement.
"""

import argparse
import sys
import time
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import check_cabin as cabin
import check_place
import cv2
import film
import game
import numpy as np
from frame_capture import PQ10_TO_NITS, decode_frame_to_scrgb

LEAD_IN = (3.82, 2.50, 2.50, 2.00, 3.67, 5.35)
EARLY = (1536, 432, 2640, 1296)
LATE = (2496, 984, 3840, 2160)
TEST = (2352, 1020, 3840, 2160)
TORSO = (slice(132, 400), slice(215, 397))  # half-size EARLY crop
SWITCHES = {"base": 0, "repeat": 0, "nobounce": 64, "diffuse": 4, "jewels": 0}
GLOSSY = {"base": 0, "repeat": 0, "even_static": 1 << 21, "odd_static": 1 << 22, "static": 3 << 21, "jewels": 0}


def sequence(arm, quality=False):
    def crop(box):
        return ",".join(f"{key}={value}" for key, value in zip(("x0", "y0", "x1", "y1"), box, strict=True))

    # At roughly 50 FPS include the last skin pose in the first crop and
    # the full bracelet turn in the second. The control runs every third frame.
    traced = arm in ("rt", "pt")
    count = (84 if quality else 104) if traced else 66
    steps = [f"cabin:{count}:3:every={3 if arm == 'game' else 1},{crop(EARLY)}"]
    if arm == "glossy":
        steps[0] += f",pt_debug={1 << 23}"
        steps.extend(
            f"{name}:4:{24 if name == 'base' else 14}:{crop(TEST)},pt_debug={bits}" for name, bits in GLOSSY.items()
        )
    elif arm in ("terms", "dark"):
        steps.extend(f"{name}:4:16:{crop(TEST)},pt_debug={bits}" for name, bits in SWITCHES.items())
    else:
        late = 60 if traced and not quality else 46
        steps.append(f"jewels:{late}:4:every={5 if arm == 'game' else 2},{crop(LATE)}")
    return ";".join(steps)


def watch(started, control):
    initial = game.log_since(started)
    if ("; capture off," if control else "; capture on,") not in initial:
        return False
    deadline = time.monotonic() + 210
    cuts = 0
    while time.monotonic() < deadline and game.game_running():
        text = game.log_since(started)
        if check_place.CRASH in text:
            return False
        count = text.count(cabin.CUT)
        if count != cuts:
            cuts = count
            shot = cabin.find_shot(text, LEAD_IN)
            if shot:
                break
        time.sleep(0.06)
    else:
        return False
    if cuts != shot[0] or not game.tap(220, False, 0):
        return False
    done = "Frame capture step written: jewels ("
    stops = ("Frame capture cancelled", check_place.CRASH, cabin.CUT)
    if not game.wait_for(started, lambda log: any(s in log[len(text) :] for s in (done, *stops)), 20, "cut 20 film"):
        return False
    log = game.log_since(started)
    return (
        done in log[len(text) :]
        and not any(s in log[len(text) :] for s in stops)
        and (control or check_place.healthy(log, len(initial)))
    )


def read(folder, name, box, count, start):
    meta, raw, size, times = film.load(folder, name)
    x, y, right, bottom = box
    if count is None:
        count = meta["frames"]
        lengths = {"cabin": (66, 84, 104), "jewels": (46, 60)}
        if count not in lengths.get(name, ()):
            raise ValueError(f"Unexpected crop length at {folder}/{name}")
    if (
        meta["crop"] != list(box)
        or meta["scale"] != 1
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["frames"] != count
        or len(times) != count
        or Path(raw).stat().st_size != count * size
        or size != (right - x) * (bottom - y) * 4
    ):
        raise ValueError(f"Wrong crop, format or incomplete capture at {folder}/{name}")
    t = np.array([(film.seconds_of(clock) - start) % 86400 for _, clock in times])
    if np.any(np.diff(t) < 0) or t[-1] > 6.4:
        raise ValueError(f"Check cut 20 timestamps for {name}")
    return np.memmap(raw, np.uint32, "r", shape=(count, bottom - y, right - x)), t


def nits(v):
    return (
        0.2627 * PQ10_TO_NITS[v & 1023] + 0.678 * PQ10_TO_NITS[(v >> 10) & 1023] + 0.0593 * PQ10_TO_NITS[v >> 20 & 1023]
    )


def cabin_skin(raw, times):
    """Three poses outside the recurring flash. Coordinates in a half-size preview of EARLY."""
    poses = (
        (0.56, ((353, 111, 389, 136), (345, 154, 368, 175), (454, 275, 484, 298), (470, 157, 490, 209))),
        (1.15, ((322, 104, 354, 122), (313, 136, 334, 151), (399, 274, 423, 308), (393, 142, 431, 200))),
        (
            1.80,
            ((275, 77, 296, 92), (265, 105, 280, 114), (340, 224, 359, 246), (338, 115, 370, 148), (73, 291, 95, 320)),
        ),
    )
    for target, patches in poses:
        i = int(np.argmin(abs(times - target)))
        if i == 0 or i + 1 >= len(times) or abs(times[i] - target) > 0.05:
            print(f"Skipped skin at +{target:.2f}s (pose outside capture)")
            continue
        print(f"Cut +{times[i]:.3f}s   median of three frames, linear BT.709")
        for label, (x, y, right, bottom) in zip(
            ("forehead", "cheek", "arm", "wall", "Tifa's arm"), patches, strict=False
        ):
            levels = []
            for frame in raw[i - 1 : i + 2]:
                crop = np.ascontiguousarray(frame[2 * y : 2 * bottom, 2 * x : 2 * right])
                h, w = crop.shape
                rgb = decode_frame_to_scrgb(crop, w, h, 24, "hdr10_pq")
                r, _, b = np.median(rgb, axis=(0, 1))
                levels.append((np.median(nits(crop)), b / max(float(r), 1e-6)))
            light, ratio = np.median(levels, axis=0)
            print(f"  {label:12s} {light:6.2f} nits   blue/red {ratio:.2f}")


def small_nits(raw):
    return np.stack([cv2.blur(nits(v[::2, ::2]), (5, 5)) for v in raw])


def pulse_sites(small, gap, search, threshold):
    # Both neighbours must be dimmer throughout the search area. Each site spans two display pixels.
    kernel = np.ones((search * gap + 1,) * 2, np.uint8)
    near = np.stack([cv2.dilate(v, kernel) for v in small])
    bracket = np.maximum(near[: -2 * gap], near[2 * gap :])
    return small[gap:-gap] - bracket > np.maximum(threshold, threshold * bracket)


def torso_frames(times):
    return np.flatnonzero((times[1:-1] > 0.75) & (times[1:-1] < 1.90))


def pulses(raw, times):
    small = small_nits(raw)
    for gap in (1, 2, 3, 4):
        bright = pulse_sites(small, gap, search=12, threshold=0.5)
        area = bright.sum(axis=(1, 2))
        i = int(area.argmax()) + gap
        print(f"±{gap} samples  peak {area.max():5d} sites  frame {i:2d}  cut +{times[i]:.3f}s")
        if gap == 1:
            # Barret's torso during the pullback, excluding the initial cut and later camera motion.
            keep = torso_frames(times)
            if len(keep):
                torso = bright[(keep, *TORSO)].sum(axis=(1, 2))
                j = keep[torso.argmax()] + 1
                print(f"  torso peak {torso.max():5d} sites  frame {j:2d}  cut +{times[j]:.3f}s")
                # A lower peak can still mean several smaller flashes. Check the individual frames too.
                peaks = (keep[torso > 100] + 1).tolist()
                print(f"  torso total {torso.sum()} over {len(keep)} frames, above 100 sites on {peaks}")


def open_shot(folder):
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    location = cabin.find_shot(log, LEAD_IN)
    if not location:
        raise ValueError("Missing the six shots leading to the cabin pullback")
    index, start = location
    shot = log.split(cabin.CUT)[index]
    tests = (folder / "base.json").exists()
    switches = GLOSSY if (folder / "even_static.json").exists() else SWITCHES
    names = list(switches) if tests else ["jewels"]
    if check_place.CRASH in log or any(
        f"Frame capture step written: {name} (" not in shot for name in ["cabin", *names]
    ):
        raise ValueError("Capture missing, interrupted or crossed a camera cut")
    return start, tests, names


def measure(folder):
    start, tests, names = open_shot(folder)
    early, early_times = read(folder, "cabin", EARLY, None, start)
    pulses(early, early_times)
    if not tests:
        cabin_skin(early, early_times)
    box = TEST if tests else LATE
    for name in names:
        raw, times = read(folder, name, box, 4 if tests else None, start)
        keep = np.ones(len(times), dtype=bool) if tests else (times >= 3.28) & (times < 4.17)
        if keep.sum() < 4:
            raise ValueError("Insufficient frames during the pullback")
        print(f"{name}  cut +{times[keep].min():.3f} to {times[keep].max():.3f}s")
        # A dark fringe can follow the bracelet even when the rest of the aisle looks right.
        # Stop before the wrist covers the patch. Coordinates in the 4K display frame.
        near_wrist = (times >= 3.28) & (times < 3.73)
        if near_wrist.any():
            x, y = 2572 - box[0], 1920 - box[1]
            patch = nits(raw[near_wrist, y : y + 172, x : x + 156])
            print(f"  beside wrist   {np.median((patch < 1).sum(axis=(1, 2))):.0f} pixels below 1 nit")
        # Broad moving regions. Skin and cloth also enter these boxes. This counts highlights,
        # not the median of the metal itself.
        for label, region in (("wrist", (2496, 1866, 2982, 2160)), ("belt", (3300, 1926, 3834, 2139))):
            a, b, c, d = np.array(region) - np.tile(box[:2], 2)
            levels = nits(raw[keep, b:d, a:c])
            peak = np.median(np.percentile(levels, 99, axis=(1, 2)))
            area = np.median((levels > 100).sum(axis=(1, 2)))
            print(f"  {label}   99th percentile {peak:.1f} nits   {area:.0f} pixels over 100 nits")
            if name in ("even_static", "odd_static"):
                # The same object can move across a boundary with its lighting history.
                # Check against the uninterrupted replays at the same poses as well.
                x, y, right, bottom = region
                yy, xx = np.mgrid[y:bottom, x:right]
                inside = (abs(xx % 128 - 64) < 44) & (abs(yy % 128 - 64) < 44)
                old = ((xx // 128 + yy // 128) % 2) == int(name == "odd_static")
                for title, select in (("static", old), ("moving", ~old)):
                    values = levels[:, inside & select]
                    print(
                        f"    {title}  p99 {np.percentile(values, 99):.1f}  above 100 nits {100 * np.mean(values > 100):.2f}%"
                    )


def replay(folder, arm, quality=False):
    from cabin_sweep import lighting_settings

    save = cabin.ROOT / "build/test_saves/ch12_bronco_start.sav"
    if not save.is_file():
        raise ValueError(f"Missing {save}")
    mode = arm if arm in ("game", "rt") else "pt"
    settings = lighting_settings(mode, quality)
    settings.update(CaptureKey="220", DumpFolder=str(folder), CaptureSequence=sequence(arm, quality))
    if arm in ("terms", "dark"):
        settings["ProbesLamps"] = "0" if arm == "dark" else "1"
        settings["LampLog"] = "1"
    return check_place.replay(folder, save, lambda started: watch(started, arm == "game"), settings)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--replay", choices=("game", "rt", "pt", "terms", "dark", "glossy"))
    parser.add_argument("--quality", action="store_true", help="use the Quality preset in this replay")
    args = parser.parse_args()
    folder = args.folder.resolve()
    if args.quality and args.replay not in ("rt", "pt"):
        parser.error("--quality requires --replay rt or pt")
    if args.replay and not replay(folder, args.replay, args.quality):
        return 1
    measure(folder)
    return 0


if __name__ == "__main__":
    sys.exit(main())
