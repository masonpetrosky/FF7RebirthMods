"""Compare swapchain captures of the same stationary view in linear light.

Take three independent control samples (game_a, game_b and game_end) around the
lighting steps. Restrict the comparison to patches that retain both the local
pattern and the original exposure across those controls. Report the same set
of patches for all steps, including the A/A error. Leave moving actors to the
shot and pose checks. This is a stability check, not a score of artistic quality.
"""

import argparse
import json
from pathlib import Path

import frame_capture as fc
import numpy as np


def frames(folder, step, crop=None):
    """Yield nits from complete, unscaled frames. Never average gamma or PQ values."""
    info = json.loads((folder / f"{step}.json").read_text(encoding="utf-8"))
    w, h, bpp = (info[k] for k in ("width", "height", "bytes_per_pixel"))
    count, path = info["frames"], folder / f"{step}.raw"
    if info.get("scale", 1) != 1 or not count or path.stat().st_size != count * w * h * bpp:
        raise ValueError(f"{path.name} needs complete native-resolution frames")
    x, y, x1, y1 = crop or (0, 0, w, h)
    if not (0 <= x < x1 <= w and 0 <= y < y1 <= h):
        raise ValueError(f"Invalid crop in {w} by {h}")
    weights = np.array([0.2126, 0.7152, 0.0722], np.float32)
    if info["dxgi_format"] == fc.DXGI_R10G10B10A2_UNORM and info["color_space"] == "hdr10_pq":
        # Equivalent to fc.decode_frame_to_scrgb, without a float RGB image for each frame.
        rgb_to_y = fc.bt2020_to_bt709(np.eye(3, dtype=np.float32)) @ weights
        table = rgb_to_y[:, None] * fc.PQ10_TO_NITS
        raw = np.memmap(path, dtype="<u4", mode="r", shape=(count, h, w))
        for frame in raw[:, y:y1, x:x1]:
            yield table[0, frame & 1023] + table[1, (frame >> 10) & 1023] + table[2, (frame >> 20) & 1023]
    else:
        for rgb, _ in fc.iter_frames_scrgb(folder, step):
            light = rgb[y:y1, x:x1] @ (80 * weights)
            if not np.isfinite(light).all():
                raise ValueError(f"Non-finite light in {step}")
            yield np.maximum(0, light)


def mean_light(folder, step, crop=None):
    source = frames(folder, step, crop)
    total = next(source)
    count = 1
    for light in source:
        total += light
        count += 1
    return total / count


def tiles(light):
    """Sixteen 4×4 area samples per 16×16 output patch."""
    h, w = light.shape
    if h % 16 or w % 16:
        raise ValueError("Use a crop with width and height divisible by 16")
    small = light.reshape(h // 4, 4, w // 4, 4).mean(axis=(1, 3))
    return small.reshape(h // 16, 4, w // 16, 4).transpose(0, 2, 1, 3).reshape(h // 16, w // 16, 16)


def matching(reference, other):
    """Keep correlated texture or patches that stay flat, including small exposure changes."""
    a = reference - reference.mean(axis=2, keepdims=True)
    b = other - other.mean(axis=2, keepdims=True)
    aa, bb = a.std(axis=2), b.std(axis=2)
    corr = (a * b).mean(axis=2) / np.maximum(1e-7, aa * bb)
    return (corr >= 0.90) | ((aa < 0.05 * reference.mean(axis=2)) & (bb < 0.075 * other.mean(axis=2)))


def compare(steps, controls, trim=0):
    ref = steps[controls[0]]
    base = ref.mean(axis=2)
    keep = base >= 0.20
    if trim:
        keep[:trim] = keep[-trim:] = False
    stops = {}
    for name, sample in steps.items():
        if sample.shape != ref.shape:
            raise ValueError("Mismatched capture sizes")
        keep &= matching(ref, sample)
        delta = np.log2(np.maximum(0.01, sample.mean(axis=2)) / np.maximum(0.01, base))
        if name in controls:
            keep &= np.abs(delta) < 0.06
        stops[name] = delta
    if not keep.any():
        raise ValueError("No stable patches. Check pose, camera, exposure and crop")
    report = {"kept": int(keep.sum()), "total": int(keep.size), "steps": {}}
    for name, shifts in stops.items():
        a = shifts[keep]
        report["steps"][name] = {
            "median_nits": float(np.median(steps[name].mean(axis=2)[keep])),
            "p05_p50_p95_stops": [float(v) for v in np.percentile(a, [5, 50, 95])],
            "over_quarter_stop_percent": float(np.mean(np.abs(a) > 0.25) * 100),
            "over_three_quarters_percent": float(np.mean(np.abs(a) > 0.75) * 100),
        }
    return report


def temporal(folder, step, crop=None):
    """Accumulate linear-light means and temporal excursions without keeping a film in memory."""
    import cv2

    info = json.loads((folder / f"{step}.json").read_text(encoding="utf-8"))
    if info.get("every", 1) != 1 or info["frames"] < 3:
        raise ValueError(f"{step} needs at least three consecutive frames")
    count = 0
    average = squares = previous = levels = jumps = None
    for count, light in enumerate(frames(folder, step, crop), 1):
        h, w = light.shape
        if h % 16 or w % 16:
            raise ValueError("Use a crop with width and height divisible by 16")
        small = cv2.resize(light, (w // 4, h // 4), interpolation=cv2.INTER_AREA)
        areas = small.reshape(h // 16, 4, w // 16, 4).transpose(0, 2, 1, 3).reshape(h // 16, w // 16, 16)
        base = areas.mean(axis=2, keepdims=True)
        # Offset avoids magnifying near-black quantization. Track individual 4×4 areas and their 16×16 parent.
        value = np.log2(np.concatenate([areas, base], axis=2) + 0.02)
        if average is None or squares is None or levels is None or jumps is None:
            average, squares = np.zeros_like(value), np.zeros_like(value)
            levels, jumps = np.zeros_like(areas), np.zeros_like(base[:, :, 0])
        delta = value - average
        average += delta / count
        squares += delta * (value - average)
        levels += areas
        if previous is not None:
            jumps += (value[:, :, -1] - previous) ** 2
        previous = value[:, :, -1]
    if count != info["frames"] or squares is None or levels is None or jumps is None:
        raise ValueError(f"Incomplete film for {step}")
    variance = np.maximum(0, squares / count)
    return {
        "patch": levels / count,
        "sd_4": np.sqrt(variance[:, :, :16].mean(axis=2)),
        "sd_16": np.sqrt(variance[:, :, -1]),
        "rms_step_16": np.sqrt(jumps / (count - 1)),
    }


def temporal_pair(folders, steps, controls, prefix="", crop=None):
    """Compare the same physical areas in two static takes. Report the controls alongside each mode."""
    keys = list(dict.fromkeys([*controls, *steps]))
    samples = {}
    layout = None
    for tag, folder in zip(("before", "after"), folders, strict=True):
        for name in keys:
            path = folder / f"{prefix}{name}.json"
            info = json.loads(path.read_text(encoding="utf-8"))
            current = tuple(info.get(k) for k in ("width", "height", "crop", "frames", "dxgi_format", "color_space"))
            if layout is not None and layout != current:
                raise ValueError(f"{path.name} changes crop, frame count or colour format")
            layout = current
            samples[tag, name] = temporal(folder, prefix + name, crop)

    ref = samples["before", controls[0]]["patch"]
    base = ref.mean(axis=2)
    keep = base >= 0.20
    for (_, name), sample in samples.items():
        patch = sample["patch"]
        keep &= matching(ref, patch)
        if name in controls:
            keep &= np.abs(np.log2((patch.mean(axis=2) + 0.02) / (base + 0.02))) < 0.06
            keep &= sample["sd_16"] < 0.03
    if not keep.any():
        raise ValueError("No repeatable areas in the controls")
    result = {"kept": int(keep.sum()), "total": int(keep.size), "units": "stops", "steps": {}}
    for (tag, name), sample in samples.items():
        result["steps"].setdefault(name, {})[tag] = {
            key + "_p50_p90": np.percentile(value[keep], [50, 90]).tolist()
            for key, value in sample.items()
            if key != "patch"
        }
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("steps", nargs="+")
    parser.add_argument("--prefix", default="")
    parser.add_argument(
        "--temporal-pair", type=Path, metavar="AFTER", help="compare consecutive frames against another take"
    )
    parser.add_argument("--controls", nargs=3, default=["game_a", "game_b", "game_end"])
    parser.add_argument("--crop", type=int, nargs=4, metavar=("X", "Y", "X1", "Y1"))
    parser.add_argument("--out", type=Path)
    args = parser.parse_args()
    if len(set(args.controls)) != 3:
        parser.error("Choose three distinct controls")
    if args.temporal_pair:
        report = temporal_pair((args.folder, args.temporal_pair), args.steps, args.controls, args.prefix, args.crop)
    else:
        steps = {
            name: tiles(mean_light(args.folder, args.prefix + name, args.crop))
            for name in dict.fromkeys([*args.controls, *args.steps])
        }
        report = compare(steps, args.controls, trim=0 if args.crop else 6)
    output = json.dumps(report, indent=2)
    if args.out:
        args.out.write_text(output + "\n", encoding="utf-8")
    print(output)


if __name__ == "__main__":
    main()
