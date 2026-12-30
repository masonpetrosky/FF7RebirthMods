"""Score two palm regions in the Costa wind route. See RayTracing/docs/lighting-tests.md.

Changes include real wind and disocclusion. Compare detail alongside change to catch
blur. Scores are in 8-bit BT.2020 PQ luma codes, independent of the cabin SDR test.
"""

import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "RayTracing" / "tools"))

# isort: split
import cv2
import film
import numpy as np
from measurements import moving_grain

FRONDS = (792, 72, 552, 432)
CROWN = (0, 30, 480, 630)
CROP = [240, 0, 1680, 720]


def pq_luma(packed):
    """BT.2020 non-constant luminance weights rounded to multiples of 1/1024."""
    red = packed & 1023
    green = (packed >> 10) & 1023
    blue = (packed >> 20) & 1023
    return np.minimum((red * 269 + green * 694 + blue * 61 + 2048) // 4096, 255).astype(np.uint8)


def frames(folder, step):
    meta, raw, size, times = film.load(folder, step)
    ticks = np.array([t for t, _ in times])
    if (
        meta["crop"] != CROP
        or (meta["width"], meta["height"]) != (1440, 720)
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or meta["scale"] != 1
        or meta["every"] != 3
        or meta["frames"] != 96
        or len(times) != 96
        or size != 1440 * 720 * 4
        or Path(raw).stat().st_size != 96 * size
        or any(film.cuts_of(folder, step))
        or meta["qpc_frequency"] <= 0
        or np.any(np.diff(ticks) <= 0)
    ):
        raise ValueError(f"{folder}: expected the complete 96-frame Costa HDR wind crop with no cuts")
    data = np.memmap(raw, mode="r", dtype="<u4", shape=(96, 720, 1440))
    for i, picture in enumerate(data):
        yield i, (ticks[i] - ticks[0]) / meta["qpc_frequency"], pq_luma(picture)


# Prefab 1 sways twice per 12-frame clip. Speed is primitive info word 31.
WALL_PERIOD = 6 / (59.9401 * 0.05)


def cycle(seconds, images):
    """Fit a mean and the clip's second harmonic to each pixel at the recorded times."""
    angle = seconds * (2 * np.pi / WALL_PERIOD)
    if seconds[-1] - seconds[0] < WALL_PERIOD:
        raise ValueError("need a full palm cycle")
    design = np.column_stack((np.ones_like(angle), np.cos(angle), np.sin(angle)))
    if np.linalg.cond(design) > 10:
        raise ValueError("too few distinct palm phases")
    weights = np.linalg.pinv(design)
    values = images.reshape(len(seconds), -1)
    return (weights[1] + 1j * weights[2]) @ values


def agreement(reference, sample):
    """Spatial similarity after allowing a common phase shift, also with time reversed."""
    scale = np.linalg.norm(reference) * np.linalg.norm(sample)
    if not scale:
        return 0.0, 0.0
    return abs(np.vdot(reference, sample)) / scale, abs(np.dot(reference, sample)) / scale


def edge_sway(seconds, patch):
    """Vertical equivalent motion of the diagonal boundary in the registered wall patch."""
    x = np.arange(65, 155)
    strips = patch[:, x - 23 + np.arange(-40, 41)[:, None], x]
    contrast = strips[:, :7].mean((0, 1)) - strips[:, -7:].mean((0, 1))
    if not np.all(contrast > 10):
        raise ValueError("expected a lit to shaded transition across each wall strip, check registration")
    # Integrate rather than threshold. For an isolated edge inside the strip,
    # translating by one pixel adds one contrast unit even if the edge is soft.
    area = strips.sum(1) / contrast
    amplitude = abs(cycle(seconds, area))
    return np.median(amplitude.reshape(6, 15), axis=1)


def match_wall(reference, target):
    """Find a translation on the game control only. Do not fit away the traced shadow's motion."""
    template = reference[115:395, 190:600]
    search = target[35:475, 110:680]
    scores = cv2.matchTemplate(search, template, cv2.TM_CCOEFF_NORMED)
    _, score, _, (x, y) = cv2.minMaxLoc(scores)
    if score < 0.95 or min(x, y) <= 0 or max(x, y) >= 160:
        raise ValueError(f"wall registration failed at {x - 80},{y - 80} (score {score:.3f})")
    return x - 80, y - 80, score


def wall_data(folder, step):
    """How much the shadow on the Costa wall moves compared with nearby sunlit plaster."""
    meta, raw, size, times = film.load(folder, step)
    if (
        meta["crop"] != [720, 90, 2020, 830]
        or (meta["width"], meta["height"], meta["frames"], meta["scale"], meta["every"]) != (1300, 740, 80, 1, 8)
        or meta["dxgi_format"] != 24
        or meta["color_space"] != "hdr10_pq"
        or len(times) != 80
        or size != 1300 * 740 * 4
        or Path(raw).stat().st_size != 80 * size
        or any(film.cuts_of(folder, step))
        or meta["qpc_frequency"] <= 0
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"{folder}: expected the complete 80-frame Costa HDR wall crop with no cuts")
    duration = (times[-1][0] - times[0][0]) / meta["qpc_frequency"]
    data = np.memmap(raw, mode="r", dtype="<u4", shape=(80, 740, 1300))
    seconds = np.array([t - times[0][0] for t, _ in times]) / meta["qpc_frequency"]
    return data, seconds, duration


def wall_mean(folder):
    data, _, _ = wall_data(folder, "game")
    return np.mean([pq_luma(p) for p in data[::8]], axis=0, dtype=np.float32)


def wall_report(folder, step, shift=None):
    data, seconds, duration = wall_data(folder, step)
    print(f"{folder}/{step}  {duration:.3f} s")
    shadow = None
    for name, x, y, right, bottom in (("shadow", 220, 145, 570, 365), ("control", 980, 140, 1190, 325)):
        if shift:
            dx, dy = shift
            x, y, right, bottom = x + dx, y + dy, right + dx, bottom + dy
        # Read the kernel radius outside each box so the blur sees the real surroundings.
        region = data[:, y - 5 : bottom + 5, x - 5 : right + 5]
        images = np.stack([cv2.GaussianBlur(pq_luma(p).astype(np.float32), (11, 11), 2)[5:-5, 5:-5] for p in region])
        low, high = np.percentile(images, [5, 95], axis=0)
        span = high - low
        print(f"  {name} p95 span {np.percentile(span, 95):.3f}, over 5 codes {np.count_nonzero(span > 5)}/{span.size}")
        if duration >= WALL_PERIOD:
            wave = cycle(seconds, images)
            print(f"    {WALL_PERIOD:.3f} s amplitude p95 {np.percentile(abs(wave), 95):.3f}")
            if name == "shadow":
                shadow = wave
                if shift:
                    print("    edge amplitude in pixels", np.round(edge_sway(seconds, images), 2))
    return shadow


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    parser.add_argument("--steps", nargs="+", default=["wind"])
    parser.add_argument("--wall", action="store_true", help="Use the wall route and its shadow metric")
    parser.add_argument("--align-wall", type=Path, help="Register to the original Costa game control folder for --wall")
    args = parser.parse_args()
    if args.align_wall and not args.wall:
        parser.error("--align-wall requires --wall")
    cv2.setNumThreads(2)
    reference = wall_mean(args.align_wall) if args.align_wall else None
    for folder in args.folders:
        waves = {}
        shift = None
        if reference is not None:
            dx, dy, score = match_wall(reference, wall_mean(folder))
            shift = (dx, dy)
            print(f"{folder} wall shift {dx},{dy} (score {score:.3f})")
        for step in args.steps:
            if args.wall:
                waves[step] = wall_report(folder, step, shift)
            else:
                report(folder, step)
        if waves.get("game") is not None:
            for step, wave in waves.items():
                if step != "game" and wave is not None:
                    same, reverse = agreement(waves["game"], wave)
                    print(f"  game vs {step} cycle similarity {same:.3f}, reversed {reverse:.3f}")


def report(folder, step):
    rows = list(moving_grain.measure(frames(folder, step), FRONDS, wall=CROWN))
    print(f"{folder}/{step}  {rows[-1]['seconds']:.3f} s across {len(rows)} intervals")
    for label, prefix in (("fronds", ""), ("crown", "wall_")):
        median, tail = np.percentile([r[prefix + "change"] for r in rows], [50, 95])
        detail = np.median([r[prefix + "detail"] for r in rows])
        print(f"  {label}: change median {median:.3f}, p95 {tail:.3f}, median detail {detail:.3f}")
    worst = max(rows, key=lambda r: r["peak"])
    print(f"  Check frame {worst['frame']} near crop pixel {worst['x']},{worst['y']}")


if __name__ == "__main__":
    main()
