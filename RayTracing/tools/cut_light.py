"""Locate changes in probe light in place, lamp, night, switching and moving-set cut recordings.

Use the shared analysis Python. Each file contains the uncut baseline followed by the cuts.
The first file selects the steady tiles for every run. A comparison uses the same seed and
frame counts, so a tile can't leave the test just because a change made it noisier.
All coordinates are zero-based tile indices. --csv writes the steady tiles for each cut.
For paired comparisons across seeds use --pairs A0 B0 A1 B1, with one file per run.
Use --rgb to show changes in channel balance beside the brightness measurements (CUT2 only).
Use --whole to check the replay's total light and localize changes by screen third.
Use --switches WARM BLUE [WARM BLUE ...] with the same seed to test real changes of light.
"""

import argparse
import csv
from dataclasses import dataclass
from pathlib import Path

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722])
WINDOWS = ((0, 1), (1, 4), (4, 12), (12, 28), (28, 60))


@dataclass
class Cuts:
    path: Path
    tile: int
    seed: int
    controls: np.ndarray
    shots: np.ndarray
    settled: np.ndarray
    steady: np.ndarray
    kind: str
    rgb: np.ndarray | None


def load(path):
    with path.open("rb") as file:
        header = file.readline(160)
    fields = header.split()
    if header.endswith(b"\n") and len(fields) == 8 and fields[0] == b"CUT1":
        kind, channels = "place", 1
    elif (
        header.endswith(b"\n")
        and len(fields) == 9
        and fields[0] == b"CUT2"
        and fields[1] in (b"place", b"lamps", b"night", b"warm", b"blue", b"moving")
    ):
        kind, channels = fields[1].decode("ascii"), 4
    else:
        raise ValueError(f"{path}: expected a CUT1 or CUT2 recording")
    tile, width, height, frames, looks, cuts, seed = map(int, fields[-7:])
    if min(tile, width, height, looks, cuts) < 1 or frames != WINDOWS[-1][1] or seed < 0:
        raise ValueError(f"{path}: invalid cut counts or dimensions")
    shape = (looks + cuts, frames, height, width, channels)
    if path.stat().st_size != len(header) + 8 * (looks + cuts) * frames * height * width * channels:
        raise ValueError(f"{path}: incomplete or extra tile data")
    raw = np.memmap(path, "<f8", "r", offset=len(header), shape=shape)
    data = raw[..., 0]
    rgb = raw[..., 1:] if channels == 4 else None
    for block in raw:
        if not np.isfinite(block).all() or block.min() < 0:
            raise ValueError(f"{path}: invalid tile light")
        if rgb is not None and not np.allclose(block[..., 0], block[..., 1:] @ LUMA, rtol=1e-9, atol=1e-12):
            raise ValueError(f"{path}: luminance and RGB differ")
    # Match RunPlayerCuts. Include the steps across uncut control blocks in the RMS.
    seen = data[:looks].reshape(-1, height, width)
    settled = seen.mean(axis=0)
    steps = np.sqrt(np.mean(np.diff(seen, axis=0) ** 2, axis=0))
    steady = (settled > 0.02 * settled.mean()) & (steps < 0.02 * settled)
    if not steady.any():
        raise ValueError(f"{path}: no steady tiles")
    return Cuts(path, tile, seed, data[:looks], data[looks:], settled, steady, kind, rgb)


def whole_light(run):
    """Use the replay's lit tiles, including the noisy ones. Each row is a shot, each column a window."""
    mask = run.settled > 0.02 * run.settled.mean()
    total = run.settled[mask].sum()
    if not total > 0:
        raise ValueError(f"{run.path}: no lit tiles")
    # Sum before taking ratios. Each third contributes to the change over the same whole-view reference.
    bands = np.array_split(np.arange(mask.shape[1]), 3)
    changes = []
    for a, b in WINDOWS:
        delta = (run.shots[:, a:b].mean(axis=1) - run.settled) * mask
        changes.append(np.stack([delta[:, :, cols].sum(axis=(1, 2)) / total for cols in bands], axis=-1))
    thirds = np.stack(changes, axis=1)
    return 1 + thirds.sum(axis=2), thirds


def whole_report(run):
    light, thirds = whole_light(run)
    print(f"{run.path}, seed {run.seed}, {len(light)} cuts, uncut mean {run.settled.mean():.4f} nits")
    print("Whole-view ratio to uncut light and contributions to its change by screen third (percentage points)")
    print("  frames     mean      min      max      left   middle    right")
    for index, (a, b) in enumerate(WINDOWS):
        levels = light[:, index]
        left, middle, right = 100 * thirds[:, index].mean(axis=0)
        print(
            f"{a:3d}-{b - 1:2d}   {levels.mean():.5f}  {levels.min():.5f}  {levels.max():.5f}"
            f"  {left:+7.3f}  {middle:+7.3f}  {right:+7.3f}"
        )


def check_pair(run, reference):
    if (
        run.kind != reference.kind
        or run.tile != reference.tile
        or run.seed != reference.seed
        or run.shots.shape != reference.shots.shape
        or run.controls.shape != reference.controls.shape
    ):
        raise ValueError(f"{run.path}: cut type, geometry, seed or sample counts differ")
    held = reference.steady
    if np.any(run.settled[held] <= 0):
        raise ValueError(f"{run.path}: a reference tile went dark")


def ratios(run, reference):
    check_pair(run, reference)
    held = reference.steady
    return run.shots[:, :, held] / run.settled[held]


def describe(r, x, y, settled):
    """Statistics across cuts and tiles after averaging within the frame window."""
    c, t = np.unravel_index(r.argmax(), r.shape)
    dim = (r < 0.8).any(axis=1).sum()
    bright = (r > 1.25).any(axis=1).sum()
    flare = (r > 1.5).any(axis=1).sum()
    rms = np.sqrt(((r - 1) ** 2).mean())
    spread = np.sqrt(r.var(axis=0).mean())
    bias = np.sqrt(((r.mean(axis=0) - 1) ** 2).mean())
    light = (r.mean(axis=0) * settled).sum() / settled.sum()
    return (
        f"{100 * rms:6.2f}% {100 * spread:6.2f}% {100 * bias:6.2f}% {light:6.3f}"
        f" {dim:7d} {bright:7d} {flare:7d} {r.min():6.3f} {r.max():6.3f}"
        f"  block {c + 1:3d}, tile ({x[t]}, {y[t]})"
    )


def report(run, reference, writer=None):
    samples = ratios(run, reference)
    mask = reference.steady
    y, x = np.nonzero(mask)
    print(f"{run.path}, seed {run.seed}, {len(x)} fixed tiles of {run.tile}x{run.tile}, {len(samples)} cuts")
    energy = run.settled[mask] / reference.settled[mask]
    print(
        f"Settled mean {run.settled.mean():.4f} nits, fixed tiles {run.settled[mask].mean():.4f} nits, "
        f"relative to reference {run.settled[mask].sum() / reference.settled[mask].sum():.4f}, "
        f"tile ratios {energy.min():.3f} to {energy.max():.3f}"
    )
    print("    frames     RMS  spread    bias  light   <0.8x  >1.25x   >1.5x    min    max  brightest")
    control = run.controls[:, 28:, mask].mean(axis=1) / run.settled[mask]
    print(f"uncut ({len(control):2d}) {describe(control, x, y, run.settled[mask])}")
    means = []
    for a, b in WINDOWS:
        window = samples[:, a:b].mean(axis=1)
        means.append(window)
        print(f" {a:3d} to {b - 1:2d} {describe(window, x, y, run.settled[mask])}")
    if writer is not None:
        for c in range(len(samples)):
            for t, (tx, ty) in enumerate(zip(x, y, strict=True)):
                writer.writerow([run.path, c + 1, tx, ty, run.settled[ty, tx], *(w[c, t] for w in means)])


def channel_shift(rgb, baseline):
    """Signed shifts of the three shares of total linear RGB, in percentage points. Black has no shares."""

    def shares(values):
        total = values.sum(axis=-1, keepdims=True)
        return np.divide(values, total, where=total > 0, out=np.full(values.shape, np.nan))

    return 100 * (shares(rgb) - shares(baseline))


def color_report(run, mask, baseline=None):
    """Compare the balance after a cut with the steady light. Average light before normalizing."""
    if run.rgb is None:
        raise ValueError(f"{run.path}: measuring color needs a CUT2 recording")
    y, x = np.nonzero(mask)
    data = run.rgb[:, :, mask]
    looks = len(run.controls)
    if baseline is None:
        baseline = data[:looks].mean(axis=(0, 1))
    print(f"{run.path}, {run.kind}, seed {run.seed}, {len(x)} tiles")
    print("Largest channel share shift in percentage points. Counts are blocks with any such tile.")
    print("    frames    p95   worst   >5 pp   black   largest shift and brightness at the same tile")
    for name, samples in [
        ("uncut", data[:looks, 28:]),
        *((f"{a}-{b - 1}", data[looks:, a:b]) for a, b in WINDOWS),
    ]:
        rgb = samples.mean(axis=1)
        shift = channel_shift(rgb, baseline)
        size = np.abs(shift).max(axis=-1)
        valid = np.isfinite(size)
        black = (~valid).any(axis=1).sum()
        if not valid.any():
            print(f"{name:>10}    n/a     n/a       0 {black:7d}")
            continue
        c, t = np.unravel_index(np.nanargmax(size), size.shape)
        k = np.abs(shift[c, t]).argmax()
        level = (rgb[c, t] @ LUMA) / (baseline[t] @ LUMA)
        print(
            f"{name:>10} {np.nanpercentile(size, 95):6.2f} {size[c, t]:7.2f}"
            f" {(size > 5).any(axis=1).sum():7d} {black:7d}   block {c + 1}, tile ({x[t]}, {y[t]}),"
            f" {'RGB'[k]} {shift[c, t, k]:+.2f} pp, {level:.3f}x light"
        )


# Alongside the 16 frames with extra probe updates, check the middle window where
# averaging first can hide a change in flicker. Steps include all window boundaries.
ERROR_WINDOWS = ((0, 16), (4, 12), (16, 60), (0, 60))


def frame_errors(samples):
    """Mean square errors per cut, before window averaging. Include steps across window boundaries."""
    sq = (samples - 1) ** 2
    steps = np.diff(samples, axis=1) ** 2
    groups = [sq[:, first:end] for first, end in ERROR_WINDOWS]
    groups.extend((steps[:, :1], steps))
    return np.stack([group.mean(axis=(1, 2)) for group in groups], axis=1)


def compare(pairs, box=None, rgb=False):
    """Paired A/B runs. Pool the uncut controls of A to give both arms one fixed scale per tile."""
    reference = pairs[0][0]
    for a, b in pairs:
        check_pair(b, a)
        if a.kind != reference.kind or a.tile != reference.tile or a.shots.shape != reference.shots.shape:
            raise ValueError("pair cut type, geometry or cut counts differ")
    if len({a.seed for a, _ in pairs}) != len(pairs):
        raise ValueError("use distinct seeds across pairs")
    mask = np.logical_and.reduce([a.steady for a, _ in pairs])
    if box is not None:
        x0, y0, x1, y1 = box
        y, x = np.indices(mask.shape)
        mask &= (x >= x0) & (x < x1) & (y >= y0) & (y < y1)
    if not mask.any():
        raise ValueError("no common steady tiles in the region")
    controls = np.mean([a.settled[mask] for a, _ in pairs], axis=0)
    print(f"Fixed tiles {mask.sum()}, cuts {sum(len(a.shots) for a, _ in pairs)}")
    print(f"Uncut light B/A {np.mean([b.settled[mask] for _, b in pairs]) / controls.mean():.4f}")
    # Resample whole cuts within each seed. Keep the tiles, frames and both arms together.
    rng = np.random.default_rng(103)
    n = len(reference.shots)
    weights = [rng.multinomial(n, np.full(n, 1 / n), size=4096) / n for _ in pairs]

    def interval(observed, means):
        if observed[0] <= 0 or np.any(means[0] <= 0):
            return "n/a"
        lo, hi = np.quantile(np.sqrt(means[1] / means[0]), [0.025, 0.975])
        return f"{observed[1] / observed[0]:.3f} [{lo:.3f}, {hi:.3f}]"

    # The extra updates run through frame 15. A quieter first frame can still cost accuracy later.
    # Use the same control and tile mask as for the window means below.
    errors = np.stack([[frame_errors(run.shots[:, :, mask] / controls) for run in pair] for pair in pairs])
    rms = np.sqrt(errors.mean(axis=(0, 2)))
    boot = np.mean([w @ e for w, e in zip(weights, errors, strict=True)], axis=0)
    print("Per-frame RMS         A       B    B/A [95%]")
    labels = [f"error {first}-{end - 1}" for first, end in ERROR_WINDOWS]
    for i, label in enumerate([*labels, "step 0-1", "steps 0-59"]):
        print(f"{label:15s} {rms[0, i]:7.2%} {rms[1, i]:7.2%}  {interval(rms[:, i], boot[:, :, i])}")

    def stats(arm, first, end):
        variance, boot, level, steps, outside = [], [], [], [], []
        bad_cuts = 0
        for pair, w in zip(pairs, weights, strict=True):
            raw = pair[arm].shots[:, first:end, mask]
            z = raw / controls
            light = z.mean(axis=1)
            centered = light - light.mean(axis=0)
            variance.append(np.mean(centered**2))
            boot.append(w @ (centered**2).mean(axis=1) - ((w @ centered) ** 2).mean(axis=1))
            level.append(np.mean(raw))
            if end - first > 1:
                steps.append(np.mean(np.diff(z, axis=1) ** 2))
            off = (light < 0.8) | (light > 1.25)
            outside.append(np.mean(off))
            bad_cuts += int(off.any(axis=1).sum())
        return (
            np.sqrt(np.mean(variance)),
            np.maximum(0, np.mean(boot, axis=0)),
            np.mean(level),
            np.sqrt(np.mean(steps)) if steps else 0,
            np.mean(outside),
            bad_cuts,
        )

    print("Frames     spread A/B    spread B/A [95%]    light B/A    steps A/B    outside 0.8-1.25 A/B    cuts A/B")
    for first, end in WINDOWS:
        a, b = (stats(i, first, end) for i in (0, 1))
        ratio = interval((a[0], b[0]), (a[1], b[1]))
        level = f"{b[2] / a[2]:.4f}" if a[2] > 0 else "n/a"
        print(
            f"{first:2d}-{end - 1:2d}    {a[0]:6.2%} {b[0]:6.2%}  {ratio:20s}"
            f"   {level:6s}   {a[3]:6.2%} {b[3]:6.2%}    {a[4]:6.2%} {b[4]:6.2%}     {a[5]:4d} {b[5]:4d}"
        )

    if rgb:
        if any(run.rgb is None for pair in pairs for run in pair):
            raise ValueError("--rgb needs CUT2 recordings for both arms")
        baseline = np.mean([a.rgb[: len(a.controls), :, mask].mean(axis=(0, 1)) for a, _ in pairs], axis=0)
        for pair in pairs:
            for run in pair:
                color_report(run, mask, baseline)


def switch_response(warm, blue, mask):
    """Measure both transitions in --switch-cuts against independently settled endpoints."""
    if warm.kind != "warm" or blue.kind != "blue" or warm.rgb is None or blue.rgb is None:
        raise ValueError("expected a warm and a blue switch recording, in that order")
    if (
        warm.seed != blue.seed
        or warm.tile != blue.tile
        or warm.rgb.shape != blue.rgb.shape
        or warm.controls.shape != blue.controls.shape
    ):
        raise ValueError("switch geometry, counts or seeds differ")
    if not mask.any():
        raise ValueError("the two lights have no common steady tiles")

    # Red and green always switch together. The blue source has neither. Take both contributions
    # in luminance units. Count even a persistent background towards the upper bound on stale light.
    def channels(rgb):
        return np.stack((rgb[..., :2] @ LUMA[:2], rgb[..., 2] * LUMA[2]), axis=-1)

    looks = len(warm.controls)
    controls = [channels(r.rgb[:looks, :, mask].mean(axis=(0, 1))) for r in (warm, blue)]
    full = np.stack((controls[0][:, 0], controls[1][:, 1]), axis=-1)
    background = np.stack((controls[1][:, 0], controls[0][:, 1]), axis=-1)
    if np.any(full <= background):
        raise ValueError("a switch control did not light its channel group above the other control")
    if np.any(background > 0.001 * full):
        raise ValueError("inactive channels exceed 0.1% of their active light in a settled control")
    result = []
    for k, run in enumerate((warm, blue)):
        samples = channels(run.rgb[looks:, :, mask]) / full
        result.append((samples[..., k], samples[..., 1 - k], background[:, 1 - k] / full[:, 1 - k]))
    return result


def switch_report(pairs):
    """Hold the first run's common steady tiles fixed. Report the light that came and the light that stayed."""
    warm, blue = pairs[0]
    check = []
    for a, b in pairs:
        check_pair(a, warm)
        check_pair(b, blue)
        if a.steady.shape != b.steady.shape:
            raise ValueError("switch geometry differs")
        check.append(switch_response(a, b, warm.steady & blue.steady))
    y, x = np.nonzero(warm.steady & blue.steady)
    print("Means weight tiles equally. Old light is relative to its own settled level before the switch.")
    print("Counts are cuts with any tile outside 0.8-1.25 of new light or above 5% of old light.")
    for pair, responses in zip(pairs, check, strict=True):
        for run, (arrived, left, background) in zip(pair, responses, strict=True):
            print(f"{run.path}, to {run.kind}, seed {run.seed}, {arrived.shape[2]} fixed tiles, {len(arrived)} cuts")
            print(f"Off channels in uncut control, mean {background.mean():.4%}, max {background.max():.4%}")
            cut, frame, tile = np.unravel_index(left.argmax(), left.shape)
            print(
                f"Peak old light in any frame {left[cut, frame, tile]:.4%}"
                f" at cut {cut + 1}, frame {frame}, tile ({x[tile]}, {y[tile]})"
            )
            print("  frames  new mean   new RMS   new off   old mean   old p95   old max   old >5%")
            for a, b in WINDOWS:
                new = arrived[:, a:b].mean(axis=1)
                old = left[:, a:b].mean(axis=1)
                off = ((new < 0.8) | (new > 1.25)).any(axis=1).sum()
                print(
                    f"{a:3d}-{b - 1:2d}   {new.mean():7.2%}   {np.sqrt(((new - 1) ** 2).mean()):7.2%} {off:9d}"
                    f"    {old.mean():7.3%}   {np.percentile(old, 95):7.3%}   {old.max():7.3%}"
                    f" {(old > 0.05).any(axis=1).sum():9d}"
                )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--rgb", action="store_true", help="also report channel share shifts (CUT2)")
    output = parser.add_mutually_exclusive_group()
    output.add_argument("--whole", action="store_true", help="measure all lit tiles as in the replay")
    output.add_argument("--csv", type=Path, help="new file with one row per cut and steady tile")
    output.add_argument("--pairs", action="store_true", help="pool A/B pairs, one control and trial per seed")
    output.add_argument(
        "--switches", action="store_true", help="measure incoming and residual light after lamp changes"
    )
    parser.add_argument(
        "--box",
        type=int,
        nargs=4,
        metavar=("X0", "Y0", "X1", "Y1"),
        help="restrict --pairs to these tiles, upper bounds excluded",
    )
    args = parser.parse_args()
    if args.switches and (args.rgb or len(args.files) % 2):
        parser.error("--switches needs warm and blue recording pairs without --rgb")
    if args.pairs and len(args.files) % 2:
        parser.error("--pairs needs a control and a trial per seed")
    if args.box and not args.pairs:
        parser.error("--box needs --pairs")
    if args.whole:
        if args.rgb:
            parser.error("--whole measures luminance only")
        for path in args.files:
            whole_report(load(path))
        return
    runs = [load(path) for path in args.files]
    if args.switches:
        switch_report(list(zip(runs[::2], runs[1::2], strict=True)))
        return
    if args.rgb and any(run.rgb is None for run in runs):
        parser.error("--rgb needs CUT2 recordings")
    if args.pairs:
        compare(list(zip(runs[::2], runs[1::2], strict=True)), args.box, args.rgb)
        return
    for run in runs:
        check_pair(run, runs[0])
    print("Spread is RMS variation between blocks. Bias is RMS error of their mean. Light is a ratio of sums.")
    print("Columns with thresholds count blocks with at least one such tile. Uncut uses frames 28 to 59.")
    if args.csv:
        with args.csv.open("x", newline="", encoding="utf-8") as out:
            writer = csv.writer(out)
            writer.writerow(["file", "cut", "x", "y", "settled_nits", *(f"f{a}_{b - 1}" for a, b in WINDOWS)])
            for run in runs:
                report(run, runs[0], writer)
    else:
        for run in runs:
            report(run, runs[0])
    if args.rgb:
        for run in runs:
            color_report(run, runs[0].steady)


if __name__ == "__main__":
    main()
