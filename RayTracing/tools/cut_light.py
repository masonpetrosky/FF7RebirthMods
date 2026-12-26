"""Locate changes in probe light in --place-cuts, --lamp-cuts and --night-cuts recordings.

Use the shared analysis Python. Each file contains the uncut baseline followed by the cuts.
The first file selects the steady tiles for every run. A comparison uses the same seed and
frame counts, so a tile can't leave the test just because a change made it noisier.
All coordinates are zero-based tile indices. --csv writes the steady tiles for each cut.
For paired comparisons across seeds use --pairs A0 B0 A1 B1, with one file per run.
Use --rgb to show changes in channel balance beside the brightness measurements (CUT2 only).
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
        and fields[1] in (b"place", b"lamps", b"night")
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
        interval = "n/a"
        if a[0] > 0 and np.all(a[1] > 0):
            lo, hi = np.quantile(np.sqrt(b[1] / a[1]), [0.025, 0.975])
            interval = f"{b[0] / a[0]:.3f} [{lo:.3f}, {hi:.3f}]"
        level = f"{b[2] / a[2]:.4f}" if a[2] > 0 else "n/a"
        print(
            f"{first:2d}-{end - 1:2d}    {a[0]:6.2%} {b[0]:6.2%}  {interval:20s}"
            f"   {level:6s}   {a[3]:6.2%} {b[3]:6.2%}    {a[4]:6.2%} {b[4]:6.2%}     {a[5]:4d} {b[5]:4d}"
        )

    if rgb:
        if any(run.rgb is None for pair in pairs for run in pair):
            raise ValueError("--rgb needs CUT2 recordings for both arms")
        baseline = np.mean([a.rgb[: len(a.controls), :, mask].mean(axis=(0, 1)) for a, _ in pairs], axis=0)
        for pair in pairs:
            for run in pair:
                color_report(run, mask, baseline)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--rgb", action="store_true", help="also report channel share shifts (CUT2)")
    output = parser.add_mutually_exclusive_group()
    output.add_argument("--csv", type=Path, help="new file with one row per cut and steady tile")
    output.add_argument("--pairs", action="store_true", help="pool A/B pairs, one control and trial per seed")
    parser.add_argument(
        "--box",
        type=int,
        nargs=4,
        metavar=("X0", "Y0", "X1", "Y1"),
        help="restrict --pairs to these tiles, upper bounds excluded",
    )
    args = parser.parse_args()
    if args.pairs and len(args.files) % 2:
        parser.error("--pairs needs a control and a trial per seed")
    if args.box and not args.pairs:
        parser.error("--box needs --pairs")
    runs = [load(path) for path in args.files]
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
