"""Ray Reconstruction's output offline (docs/plan.md, "Ray Reconstruction offline") against what it was given.

    rr_compare.py <output .r11> (--input <R16G16B16A16 texels> | --frames-dir <folder>) [--png <file>]
        [--box x0,y0,x1,y1] [--metal <G-buffer B texels>]

The output: ../NpcMotion's rr_frames (3840 x 2160 R11G11B10_FLOAT, raw), each 2 x 2 block averaged to
the render pixel it covers (1920 x 1080). The input: one colour (the capture's upscaler input), or the mean of the
frames probes_test --rr-frames wrote (color_NNN.bin). On the pixels whose input luminance is above 1/64 of the view's
median: the output's luminance over the input's, its median and the 10th and 90th percentiles of |ratio - 1|; the same
away from edges (log2 luminance's Sobel gradient under 1; check 1: the game's own frame comes back within 2% at the
median and 5% at the 90th there; 9367: 1.4% and 3.9%); and the same in --box (render pixels). With
--metal, in the box only its metal (G-buffer B's byte 2 over half): the contrast, the spread of log2 luminance from its
10th to its 90th percentile, of the input and the output (the sword: matte when the output's is well under the
input's). --png: the input and the output side by side in the box (or the whole view at half size), luminance on one
log scale (white 4x the input's 90th percentile there, black 1/256 of white).
"""
import argparse
import glob
import os

import numpy as np
from PIL import Image
from scipy.ndimage import sobel

W, H = 1920, 1080


def unpack_r11(path):
    v = np.fromfile(path, np.uint32)[:4 * W * H].reshape(2 * H, 2 * W)

    def small(bits, mantissa):
        e = (bits >> mantissa).astype(np.int32)
        m = (bits & ((1 << mantissa) - 1)).astype(np.float32) / (1 << mantissa)
        return np.where(e == 0, np.ldexp(m, -14), np.ldexp(1 + m, e - 15)).astype(np.float32)

    rgb = np.stack([small(v & 0x7FF, 6), small((v >> 11) & 0x7FF, 6), small((v >> 22) & 0x3FF, 5)], -1)
    return rgb.reshape(H, 2, W, 2, 3).mean((1, 3))


def half4(path):
    return np.fromfile(path, np.float16)[:W * H * 4].reshape(H, W, 4)[..., :3].astype(np.float32)


def lum(rgb):
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def spread(values):
    return float(np.percentile(values, 90) - np.percentile(values, 10)) if values.size else float("nan")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("output")
    parser.add_argument("--input")
    parser.add_argument("--frames-dir")
    parser.add_argument("--png")
    parser.add_argument("--box")
    parser.add_argument("--metal")
    args = parser.parse_args()
    out = unpack_r11(args.output)
    if args.input:
        inp = half4(args.input)
    else:
        files = sorted(glob.glob(os.path.join(args.frames_dir, "color_*.bin")))
        inp = np.zeros((H, W, 3), np.float32)
        for f in files:
            inp += half4(f) / len(files)
        print(f"the input: the mean of {len(files)} frames")
    li, lo = lum(np.maximum(inp, 0)), lum(out)
    lit = li > np.median(li) / 64
    ratio = lo[lit] / li[lit]
    dev = np.abs(ratio - 1)
    print(f"the view ({100 * lit.mean():.1f}% of it lit): output/input median {np.median(ratio):.4f}, |ratio - 1| "
          f"10th {np.percentile(dev, 10):.4f}, median {np.median(dev):.4f}, 90th {np.percentile(dev, 90):.4f}")
    log_in = np.log2(np.maximum(li, 1e-12))
    flat = lit & (np.hypot(sobel(log_in, 0), sobel(log_in, 1)) < 1)  # not an edge: log2 luminance's Sobel under 1
    fdev = np.abs(lo[flat] / li[flat] - 1)
    print(f"away from edges ({100 * flat.mean():.1f}% of the view): |ratio - 1| median {np.median(fdev):.4f}, 90th "
          f"{np.percentile(fdev, 90):.4f}")
    # Check 2's tiles: each 64 px tile's light, the output's sum over the input's (the walls and the floor within 5%
    # at the median tile).
    t_in = li[:H // 64 * 64, :].reshape(H // 64, 64, W // 64, 64).sum((1, 3))
    t_out = lo[:H // 64 * 64, :].reshape(H // 64, 64, W // 64, 64).sum((1, 3))
    tdev = np.abs(t_out / np.maximum(t_in, 1e-12) - 1).ravel()
    print(f"64 px tiles ({tdev.size}): output/input |ratio - 1| median {np.median(tdev):.4f}, 90th "
          f"{np.percentile(tdev, 90):.4f}")
    box = tuple(map(int, args.box.split(","))) if args.box else (0, 0, W, H)
    x0, y0, x1, y1 = box
    sl = np.s_[y0:y1, x0:x1]
    blit = lit[sl]
    bratio = (lo[sl] / np.maximum(li[sl], 1e-12))[blit]
    bdev = np.abs(bratio - 1)
    print(f"the box {box}: output/input median {np.median(bratio):.4f}, |ratio - 1| median {np.median(bdev):.4f}, "
          f"90th {np.percentile(bdev, 90):.4f}")
    if args.metal:
        b = np.fromfile(args.metal, np.uint8)[:W * H * 4].reshape(H, W, 4)
        metal = (b[..., 2] > 127)[sl] & blit
        lin, lout = np.log2(np.maximum(li[sl][metal], 1e-12)), np.log2(np.maximum(lo[sl][metal], 1e-12))
        print(f"the box's metal ({metal.sum()} pixels): contrast (log2, 10th to 90th) input {spread(lin):.2f}, output "
              f"{spread(lout):.2f}; output/input by the sum {lo[sl][metal].sum() / li[sl][metal].sum():.4f}")
    if args.png:
        a, o = li[sl], lo[sl]
        white = 4 * np.percentile(a[blit], 90) if blit.any() else 1.0
        black = white / 256

        def shade(x):
            return (np.clip((np.log2(np.maximum(x, black)) - np.log2(black)) / 8, 0, 1) * 255).astype(np.uint8)

        sheet = np.concatenate([shade(a), np.full((a.shape[0], 4), 255, np.uint8), shade(o)], 1)
        img = Image.fromarray(sheet)
        if not args.box:
            img = img.resize((img.width // 2, img.height // 2), Image.Resampling.BOX)
        else:
            img = img.resize((img.width * 2, img.height * 2), Image.Resampling.NEAREST)
        img.save(args.png)
        print(f"written {args.png}")


if __name__ == "__main__":
    main()
