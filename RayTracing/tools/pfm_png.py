"""PFM pictures (tests/gi_test.cpp's --images) as PNGs to look at: pfm_png.py <in.pfm> <out.png> [--scale S] [--gray]
Linear RGB times --scale (default: 1 over the 99th percentile's luminance, so most of the picture is below white),
then Reinhard's x / (1 + x) per channel and sRGB. --gray: the luminance alone (to judge by brightness alone).
Run with Documents\\Tools\\Python\\analysis (numpy, Pillow).
"""
import argparse

import numpy as np
from PIL import Image


def read_pfm(path):
    with open(path, "rb") as f:
        kind = f.readline().strip()
        width, height = (int(x) for x in f.readline().split())
        scale = float(f.readline())
        data = np.frombuffer(f.read(), "<f4" if scale < 0 else ">f4")
    channels = 3 if kind == b"PF" else 1
    return np.flipud(data.reshape(height, width, channels)).astype(np.float64)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("pfm")
    parser.add_argument("png")
    parser.add_argument("--scale", type=float, default=0)
    parser.add_argument("--gray", action="store_true")
    args = parser.parse_args()
    rgb = np.nan_to_num(read_pfm(args.pfm), nan=0, posinf=0, neginf=0)
    lum = 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]
    scale = args.scale or 1 / max(np.percentile(lum, 99), 1e-12)
    x = (lum[..., None] if args.gray else rgb) * scale
    x = np.clip(x / (1 + x), 0, 1)
    srgb = np.where(x <= 0.0031308, 12.92 * x, 1.055 * np.power(x, 1 / 2.4) - 0.055)
    out = (srgb * 255 + 0.5).astype(np.uint8)
    Image.fromarray(out[..., 0] if args.gray else out).save(args.png)
    print(f"{args.png}: {rgb.shape[1]} x {rgb.shape[0]}, scale {scale:.4g}")


if __name__ == "__main__":
    main()
