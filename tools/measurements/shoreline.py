"""Score the Costa del Sol and Chapter 12 river HDR controls described in lighting-tests.md.

Run with the analysis Python and a folder from either route.
The patch coordinates are specific to that framing. Check the crops
before interpreting a new take. Reflection controls share the same wave
within each sequence. The two sequences can have different wave phases.
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import shared_python  # noqa: F401

# isort: split
import cv2
import numpy as np
from measurements import water_motion as water


def load_frames(folder, name, crop, every, count):
    meta, raw, size, times = water.film.load(folder, name)
    x, y, right, bottom = crop
    width, height = right - x, bottom - y
    if (
        meta["crop"] != crop
        or meta["scale"] != 1
        or meta["every"] != every
        or meta["color_space"] != "hdr10_pq"
        or meta["dxgi_format"] != 24
        or meta["cuts"]
        or size != width * height * 4
        or Path(raw).stat().st_size != size * count
        or len(times) != count
        or np.any(np.diff([t for t, _ in times]) <= 0)
    ):
        raise ValueError(f"{name}: expected {count} complete frames of the fixed 4K HDR view")
    return np.memmap(raw, dtype="<u4", mode="r", shape=(count, height, width))


TOGGLES = ("rt0", "rt1", "pt0", "pt1", "back0")
PROBES = {"plain": 0, "dark": 24576, "lit": 16384}


def toggle_sequence():
    return ";".join(
        f"{mode}{probe}:8:380:x0=790,y0=700,x1=1510,y1=1160,"
        f"path_traced={int(mode.startswith('pt'))},reflections={mode[-1]},capture_test={value}"
        for mode in TOGGLES
        for probe, value in PROBES.items()
    )


def check_toggle_log(log):
    steps = re.split(r"Frame capture step (?=\d+/)", log)
    if len(steps) != 16 or steps[-1].count("Capture done: 120 frames (15 steps)") != 1:
        raise ValueError("expected one complete water toggle sequence")
    for i, (step, spec) in enumerate(zip(steps[1:], toggle_sequence().split(";"), strict=True), 1):
        name = spec.split(":")[0]
        if not step.startswith(f"{i}/15: {name} (8 frames, settle 380)"):
            raise ValueError(f"expected {name} at step {i}")
        # The first one-second window may include work from the preceding setting.
        body = step.split("Capture done:")[0]
        modes = re.findall(r"Ambient light ours \((\w+)", body)[1:]
        work = re.findall(r"Water reflections: draws (\d+), passes (\d+), skipped (\d+)", body)[1:]
        expected = "PathIndirect" if name.startswith("pt") else "RR"
        enabled = name.startswith(("rt1", "pt"))
        if not modes or any(mode != expected for mode in modes):
            raise ValueError(f"{name}: wrong or missing lighting mode")
        if not work or any(int(d) == 0 or p != (d if enabled else "0") or s != "0" for d, p, s in work):
            raise ValueError(f"{name}: missing or unexpected water passes")


def toggle_report(folder):
    check_toggle_log((folder / "ReShade.log").read_text(encoding="utf-8", errors="replace"))
    print("Median absolute stops vs dark: normal water, marked water, worst rock control")
    for mode in TOGGLES:
        plain, dark, lit = (
            np.mean(
                [water.brightness(f) for f in load_frames(folder, mode + probe, [790, 700, 1510, 1160], 1, 8)[2:]],
                axis=0,
            )
            for probe in PROBES
        )
        delta = np.abs(np.stack([plain, lit]) - dark)
        normal, marked = np.median(delta[:, 244:350, 220:440], axis=(1, 2))
        dry = np.median(delta[:, 50:125, 250:420], axis=(1, 2)).max()
        print(f"{mode:6} {normal:.3f} {marked:.3f} {dry:.3f}")
        active = mode in ("rt1", "pt0", "pt1")
        if dry > 0.1 or not (normal > 0.3 and marked > 1 if active else max(normal, marked) < 0.1):
            raise ValueError(f"{mode}: check framing and reflection response")


def measure(folder, name, crop, every, patches):
    frames = load_frames(folder, name, crop, every, 10)
    values = []
    for left, top, end, base in patches:
        v = np.array([water.brightness(frame[top:base, left:end]).mean() for frame in frames])
        values.append(v)
    return np.stack(values)


def report(folder, names, crop, every, patches):
    print("              dry sand    wash     water   largest step (stops)")
    for name in names:
        steps = measure(folder, name, crop, every, patches)
        levels = 2 ** steps.mean(axis=1) - 0.05
        print(f"{name:12} " + " ".join(f"{n:8.2f}" for n in levels) + f"    {np.abs(np.diff(steps)).max():.4f}")


def shoreline_contrast(folder):
    """Measure the brightest local transitions including the wave, not just its previous location."""
    rows = np.arange(155, 360)
    columns = np.round(625 - 1.2 * rows).astype(int)[:, None] + np.arange(-100, 101)
    print("Median strongest horizontal contrast over eight pixels (stops), 205 rows")
    for suffix in ("old", "repeat", "fade", "again", "rtold", "rtnew"):
        frames = load_frames(folder, "line" + suffix, [1450, 380, 2800, 940], 1, 12)
        rgb = np.mean(
            [water.frame_capture.decode_frame_to_scrgb(frame, 1350, 560, 24, "hdr10_pq") for frame in frames[4:]],
            axis=0,
        )
        luminance = rgb @ np.float32([17.008, 57.216, 5.776])
        log_blue_red = np.log2(np.maximum(rgb[:, :, 2], 1e-5) / np.maximum(rgb[:, :, 0], 1e-5))
        values = []
        for image in (np.log2(np.maximum(0, luminance) + 0.05), log_blue_red):
            band = cv2.GaussianBlur(image, (9, 9), 2)[rows[:, None], columns]
            contrast = np.abs(band[:, 8:] - band[:, :-8])
            values.append(np.median(contrast.max(axis=1)))
        print(f"{suffix:8} luminance {values[0]:.4f}   blue/red {values[1]:.4f}")


# Full-resolution crop, then a polyline along the water in crop-local pixels.
# Exclude subtitles, wing tips and nearby reflections outside the contact band.
RIVER = {
    "rock": ([480, 620, 1560, 1090], [(460, 255), (620, 250), (775, 255), (850, 250)]),
    "float": ([1450, 1160, 2670, 1840], [(603, 455), (690, 478), (726, 518), (810, 495), (937, 391)]),
    "bank": ([820, 410, 2300, 960], [(360, 377), (520, 390), (727, 354), (820, 343)]),
    "cliff": ([0, 470, 1450, 1350], [(45, 600), (475, 604), (760, 552), (1220, 460), (1380, 374)]),
    "touch": ([740, 300, 2700, 1090], [(130, 265), (593, 449), (840, 389), (1020, 439), (1620, 313)]),
}


def contact_band(image, line, radius=48):
    """Sample columns across the boundary. Reject out-of-frame guides, never wrap."""
    xs, ys = np.asarray(line).T
    if np.any(np.diff(xs) <= 0) or xs[0] < 0 or xs[-1] >= image.shape[1]:
        raise ValueError("expected increasing contact columns inside crop")
    x = np.arange(xs[0], xs[-1] + 1)
    y = np.rint(np.interp(x, xs, ys)).astype(int) + np.arange(-radius, radius + 1)[:, None]
    if y.min() < 0 or y.max() >= image.shape[0]:
        raise ValueError("contact band outside crop")
    return image[y, x]


def river_metrics(old, repeat, fade, again, rtold, rtnew):
    """Absolute stop differences and median peak vertical eight-pixel step per column."""

    def peak(band):
        return np.median(np.abs(band[8:] - band[:-8]).max(axis=0))

    before = (old + repeat) / 2
    after = (fade + again) / 2
    control = np.maximum(abs(old - repeat), abs(fade - again))
    changes = [np.abs(after - before), control, np.abs(rtnew - rtold)]
    return [np.percentile(d, 95) for d in changes] + [peak(b) for b in (before, after, rtold, rtnew)]


def translation(reference, sample):
    """Fit translation only. Do not resample the images used for the contrast test."""
    quality, matrix = cv2.findTransformECC(
        reference,
        sample,
        np.eye(2, 3, dtype=np.float32),
        cv2.MOTION_TRANSLATION,
        (cv2.TERM_CRITERIA_COUNT | cv2.TERM_CRITERIA_EPS, 100, 1e-6),
    )
    if quality < 0.98:
        raise ValueError("pontoon registration failed; check framing")
    return matrix[:, 2]


def river_take(folder, name, crop):
    frames = load_frames(folder, name, crop, 1, 12)
    mean = np.mean([water.brightness(f) for f in frames[4:]], axis=0)
    return cv2.GaussianBlur(mean, (9, 9), 2)


def interleaved_changes(samples):
    """ABBA BAAB, then two balanced contrasts orthogonal to the fade and linear drift."""
    if len(samples) != 8 or not np.isfinite(samples).all():
        raise ValueError("need eight finite contact bands")
    a, b, c, d, e, f, g, h = samples
    forward = (b + c - a - d) / 2
    reverse = (e + h - f - g) / 2
    outer = (c + d + e + f - a - b - g - h) / 4
    return (forward + reverse) / 2, (forward - reverse) / 2, outer


def pontoon_report(folder):
    crop, line = RIVER["float"]
    for mode in ("pt", "rt"):
        frames = [river_take(folder, mode + str(i), crop) for i in range(8)]
        bands = [contact_band(frame, line) for frame in frames]
        fields = [frame[340:530, 555:800].copy() for frame in frames]
        shifts = [translation(fields[0], field) for field in fields[1:]]
        print(mode, "maximum displacement (px)", f"{np.linalg.norm(shifts, axis=1).max():.3f}")
        for name, delta in zip(("fade", "repeat", "middle"), interleaved_changes(bands), strict=True):
            print(
                f"  {name:6} absolute stops p95 {np.percentile(abs(delta), 95):.4f} p99 {np.percentile(abs(delta), 99):.4f}"
            )


def river_report(folder):
    print("Stops   p95 PT  A/A max  p95 RT   PT step off/on   RT step off/on")
    for prefix, (crop, line) in RIVER.items():
        bands, pontoon = [], []
        for suffix in ("old", "repeat", "fade", "again", "rtold", "rtnew"):
            blurred = river_take(folder, prefix + suffix, crop)
            bands.append(contact_band(blurred, line))
            if prefix == "float" and not suffix.startswith("rt"):
                pontoon.append(blurred[340:530, 555:800].copy())
        print(f"{prefix:6} " + " ".join(f"{v:7.4f}" for v in river_metrics(*bands)))
        if pontoon:
            shifts = [translation(pontoon[0], frame) for frame in pontoon[1:]]
            print("  PT float shifts from first take (px):", " ".join(f"({x:.3f},{y:.3f})" for x, y in shifts))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: shoreline.py CAPTURE_FOLDER (original controls, fade trial or Chapter 12 river)")
    root = Path(sys.argv[1])
    if sys.argv[1] == "--toggle-sequence":
        print(toggle_sequence())
        sys.exit(0)
    if (root / "rt0plain.json").is_file():
        toggle_report(root)
        sys.exit(0)
    if (root / "pt0.json").is_file():
        pontoon_report(root)
        sys.exit(0)
    if (root / "rockold.json").is_file():
        river_report(root)
        sys.exit(0)
    if (root / "lineold.json").is_file():
        shoreline_contrast(root)
        sys.exit(0)
    print("Frozen shore, geometric mean nits")
    report(
        root,
        ("native", "native2", "rtplain", "rton", "trace"),
        [100, 360, 1750, 1260],
        1,
        [(120, 300, 340, 480), (1090, 540, 1150, 640), (1310, 370, 1500, 480)],
    )
    print("Second freeze, geometric mean nits")
    report(
        root,
        ("flive", "fagain", "fdark", "fsupport", "foff", "frt"),
        [140, 390, 1600, 1095],
        2,
        [(80, 270, 300, 450), (590, 470, 710, 550), (1070, 350, 1340, 580)],
    )
