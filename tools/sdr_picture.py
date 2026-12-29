"""An HDR picture as a PNG shows it: white at 203 nits, what is brighter squeezed in up to 1000 nits, each colour in its
own hue.

One factor for a pixel's three colours, by the strongest of them. Until 2026-12-28 each had its own, as film has: red over
white was squeezed and green under it was not, and a fire that is orange on the screen came out yellow in our pictures.
"""

import shared_python  # noqa: F401

# isort: split
import numpy as np

WHITE, PEAK = 203.0, 1000.0  # nits


def to_sdr(rgb_scrgb):
    """scRGB (1.0 = 80 nits) as 8-bit sRGB."""
    x = np.maximum(rgb_scrgb, 0.0) * (80.0 / WHITE)
    most, white = x.max(axis=-1, keepdims=True), PEAK / WHITE
    shown = np.clip(x * ((1.0 + most / (white * white)) / (1.0 + most)), 0.0, 1.0)
    srgb = np.where(shown <= 0.0031308, 12.92 * shown, 1.055 * np.power(shown, 1 / 2.4) - 0.055)
    return (np.clip(srgb, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)
