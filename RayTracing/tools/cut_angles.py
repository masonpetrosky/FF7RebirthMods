"""Choose the turn between the sets of 256 rays in RecordUpdateAsked, without any captures.

Take a circular opening on the sphere with uniform random axis and uniform fraction of the sphere.
For a pair of rays a chord d apart, the probability both pass through it is 1/2 - d/8. The expected
squared error of the fraction that get through is therefore (4/3 - mean chord) / 8, including the
pairs of each ray with itself. Only the relative turn matters. A random rotation of the entire set
in the renderer keeps the estimate unbiased. This model does not include occlusion or later bounces.
"""

import numpy as np

RAYS = 256
DIVISIONS = 1024
# The first and last displayed sets matter most. Sample three points in between.
PREFIXES = (4, 4, 4, 7, 11, 15, 19, 19, 19)


def covariance():
    i = np.arange(RAYS)
    z = 1 - (2 * i + 1) / RAYS
    r = np.sqrt(1 - z**2)
    phase = i * (2 * np.pi * 0.618033988749895)
    a = 2 - 2 * np.outer(z, z)
    b = 2 * np.outer(r, r)
    delta = phase[:, None] - phase[None, :]
    angles = np.linspace(0, np.pi, DIVISIONS // 2 + 1)
    means = [np.sqrt(np.maximum(0, a - b * np.cos(delta + angle))).mean() for angle in angles]
    return (4 / 3 - np.r_[means, means[-2:0:-1]]) / 8


def errors():
    cov = covariance()
    step = np.arange(DIVISIONS // 2 + 1)
    # For n batches the n-i pairs at distance i contribute twice. Divide by the variance of n
    # independent random rotations (cov[0]/n) to compare the prefix lengths on equal terms.
    return {
        n: np.sqrt(1 + sum(2 * (n - i) * cov[i * step % DIVISIONS] for i in range(1, n)) / (n * cov[0]))
        for n in sorted(set(PREFIXES))
    }


def main():
    relative = errors()
    best = int(np.argmin(np.mean([relative[n] for n in PREFIXES], axis=0)))
    print(f"Step {best}/{DIVISIONS} turns, RMS relative to independent rotations")
    for n, error in relative.items():
        print(f"{n:2d} batches  {error[best]:.3f}")


if __name__ == "__main__":
    main()
