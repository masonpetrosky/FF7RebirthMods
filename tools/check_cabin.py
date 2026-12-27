"""Check Chapter 12 cabin reflections, with the shared analysis Python from the repository root.

tools/check_cabin.py FOLDER             measure a recorded session
tools/check_cabin.py FOLDER --replay    create FOLDER with one flight, close, then measure

4K HDR, English Chapter 12 opening. Each labelled sequence uses the same cut for the original
one-metre trace, the longer trace and two opposite checkerboards. See RayTracing/docs/recon.md.
"""

import argparse
import sys
import time
from pathlib import Path

import shared_python  # noqa: F401

# isort: split
import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "RayTracing" / "tools"))
import check_place
import film
import frame_capture
import game

ROOT = Path(__file__).resolve().parents[1]
CUT = ": a camera cut;"  # Ray Reconstruction's line, or DLSS Super Resolution's without it
STEPS = {"long": 0, "even_short": 1, "odd_short": 8, "short": 9, "restored": 0}
SEQUENCE = ";".join(f"{name}:4:17:scale=2,pt_debug={bits}" for name, bits in STEPS.items())
# Half-resolution capture coordinates, x/y, right and bottom excluded.
BOXES = {14: (1314, 393, 1467, 600), 20: (754, 380, 909, 698), 24: (750, 165, 1095, 495), 27: (1218, 132, 1860, 446)}


FIRST_SHOT = (4.01, 4.00, 1.67, 1.97, 2.18)


def find_shot(log, lead_in):
    # A reset at the title sometimes adds a cut before the flight.
    times = [film.seconds_of(line[:12]) for line in log.splitlines() if CUT in line]
    for i in range(len(lead_in), len(times)):
        if all(
            abs((times[j + 1] - times[j]) % 86400 - duration) < 0.22
            for j, duration in enumerate(lead_in, i - len(lead_in))
        ):
            return i + 1, times[i]
    return None


def watch(started, folder):
    initial = game.log_since(started)
    deadline = time.monotonic() + 230
    river = None
    offset = None
    seen = 0
    for target in BOXES:
        while time.monotonic() < deadline:
            text = game.log_since(started)
            if check_place.CRASH in text or not game.game_running():
                return False
            count = text.count(CUT)
            if offset is None and count != seen:
                seen = count
                match = find_shot(text, FIRST_SHOT)
                if match:
                    offset = match[0] - min(BOXES)
            cut = count - offset if offset is not None else 0
            if cut > target:
                print(f"Missed cut {target}")
                return False
            if cut >= 26 and river is None:
                river = time.monotonic() + 58
            if cut == target and (river is None or time.monotonic() >= river):
                break
            time.sleep(0.09)
        else:
            print(f"Timed out waiting for cut {target}")
            return False
        print(f"{game.now()} cut {target}", flush=True)
        before = len(text)
        if not game.tap(220, False, 0):
            return False
        if not game.wait_for(
            started,
            lambda log, start=before: "Frame capture step written: restored" in log[start:] or check_place.CRASH in log,
            25,
            "cabin sequence",
        ):
            return False
        text = game.log_since(started)
        if check_place.CRASH in text or CUT in text[before:]:
            print("Interrupted capture or camera changed within the comparison")
            return False
        dest = folder / str(target)
        dest.mkdir()
        for step in STEPS:
            for ext in ("json", "raw", "times.txt"):
                path = folder / f"{step}.{ext}"
                path.rename(dest / path.name)
    return check_place.healthy(game.log_since(started), len(initial))


def luminance(folder, step, box):
    x, y, right, bottom = box
    samples = []
    for frame, meta in frame_capture.iter_frames_scrgb(folder, step):
        if frame.shape[:2] != (1080, 1920) or meta["color_space"] != "hdr10_pq" or meta["scale"] != 2:
            raise ValueError("Expected a half-size 4K HDR10 capture")
        samples.append(frame[y:bottom, x:right] @ np.array([0.2126, 0.7152, 0.0722], np.float32) * 80)
    if len(samples) != 4:
        raise ValueError(f"{folder}/{step}: expected four frames, got {len(samples)}")
    return np.mean(samples, axis=0)


def squares(box, image, short_parity):
    x, y, right, bottom = box
    yy, xx = np.mgrid[y:bottom, x:right]
    # Thirty squares across, less a rim where reconstruction can blend across an edge.
    inside = (xx % 64 >= 12) & (xx % 64 < 52) & (yy % 64 >= 12) & (yy % 64 < 52)
    short = (xx // 64 + yy // 64) % 2 == short_parity
    return float(np.median(image[inside & short])), float(np.median(image[inside & ~short]))


def measure(folder):
    log = (folder / "ReShade.log").read_text(encoding="utf-8")
    match = find_shot(log, FIRST_SHOT)
    if not match:
        raise ValueError("Missing the shots leading to the first seat")
    offset = match[0] - min(BOXES)
    shots = log.split(CUT)
    ok = check_place.CRASH not in log and "; capture on," in log
    for cut, box in BOXES.items():
        if cut + offset >= len(shots) or not all(
            f"Frame capture step written: {step} (" in shots[cut + offset] for step in STEPS
        ):
            raise ValueError(f"Sequence absent or crossed a camera cut at {cut}")
        images = {s: luminance(folder / str(cut), s, box) for s in STEPS}
        new, old, again = (float(np.median(images[s])) for s in ("long", "short", "restored"))
        print(f"Cut {cut}, nits   long {new:.2f}   short {old:.2f}   restored {again:.2f}")
        if cut == 27:
            # Static rock, same view. Allow some idle camera drift and reconstruction noise.
            low = [np.percentile(images[s], 10) for s in ("long", "short", "restored")]
            print("  Cliff 10th percentile", *(f"{v:.2f}" for v in low))
            ok &= bool(min(low) > 0 and max(low) <= 1.05 * min(low))
            continue
        for parity, step in enumerate(("even_short", "odd_short")):
            a, b = squares(box, images[step], parity)
            print(f"  {step}   short {a:.2f}   long {b:.2f}")
            # A large leak in both assignments, with detail above black in the correction.
            ok &= 0.5 < b < a / 2
        if cut == 24:
            # Full face, first pose. The game's median was 3.31 nits on this save.
            ok &= 1.65 < new < 6.62
    return ok


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--replay", action="store_true")
    args = parser.parse_args()
    folder = args.folder.resolve()
    if args.replay:
        save = ROOT / "build/test_saves/ch12_bronco_start.sav"
        if not save.is_file():
            parser.error(f"Missing {save}")
        settings = {
            "CaptureKey": "220",
            "Capture": "1",
            "Enabled": "1",
            "LightingMode": "2",
            "PathQuality": "0",
            "BouncedLight": "1.00",
            "LogSeconds": "1",
            "DumpFolder": str(folder),
            "CaptureSequence": SEQUENCE,
        }
        if not check_place.replay(folder, save, lambda started: watch(started, folder), settings):
            return 1
    ok = measure(folder)
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
