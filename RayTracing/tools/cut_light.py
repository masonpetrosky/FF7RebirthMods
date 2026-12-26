"""Locate persistent changes in probe light in --place-cuts recordings.

Use the shared analysis Python. Each file contains the uncut baseline followed by the cuts.
The first file selects the steady tiles for every run. A comparison uses the same seed and
frame counts, so a tile can't leave the test just because a change made it noisier.
All coordinates are zero-based tile indices. --csv writes the steady tiles for each cut.
"""

import argparse
import csv
from dataclasses import dataclass
from pathlib import Path

import numpy as np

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


def load(path):
    with path.open("rb") as file:
        header = file.readline(160)
    fields = header.split()
    if not header.endswith(b"\n") or len(fields) != 8 or fields[0] != b"CUT1":
        raise ValueError(f"{path}: expected a CUT1 recording")
    tile, width, height, frames, looks, cuts, seed = map(int, fields[1:])
    if min(tile, width, height, looks, cuts) < 1 or frames != WINDOWS[-1][1] or seed < 0:
        raise ValueError(f"{path}: invalid cut counts or dimensions")
    shape = (looks + cuts, frames, height, width)
    if path.stat().st_size != len(header) + 8 * (looks + cuts) * frames * height * width:
        raise ValueError(f"{path}: incomplete or extra tile data")
    data = np.memmap(path, "<f8", "r", offset=len(header), shape=shape)
    if not np.isfinite(data).all() or data.min() < 0:
        raise ValueError(f"{path}: invalid luminance")
    # Match RunPlayerCuts. Include the steps across uncut control blocks in the RMS.
    seen = data[:looks].reshape(-1, height, width)
    settled = seen.mean(axis=0)
    steps = np.sqrt(np.mean(np.diff(seen, axis=0) ** 2, axis=0))
    steady = (settled > 0.02 * settled.mean()) & (steps < 0.02 * settled)
    if not steady.any():
        raise ValueError(f"{path}: no steady tiles")
    return Cuts(path, tile, seed, data[:looks], data[looks:], settled, steady)


def check_pair(run, reference):
    if (
        run.tile != reference.tile
        or run.seed != reference.seed
        or run.shots.shape != reference.shots.shape
        or run.controls.shape != reference.controls.shape
    ):
        raise ValueError(f"{run.path}: geometry, seed or sample counts differ")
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--csv", type=Path, help="new file with one row per cut and steady tile")
    args = parser.parse_args()
    runs = [load(path) for path in args.files]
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


if __name__ == "__main__":
    main()
