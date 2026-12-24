"""The props' light against the path-traced reference, in the characters' pass and in the environment's (build 54).

probes_test --character-flares N --images <prefix> with the variants kindall, kindchars, addon0 and addon0chars
(tools/run_f8760.sh ... --flares-only addon0,addon0chars,kindall,kindchars --images <prefix>) writes each
variant's mean light a pixel over the frames and the reference (every bounce, the environment alone, every 4th pixel
each way). The characters and props are the pixels kindall shows as the characters' (details bit 1: 500 x the
exposure), the characters those kindchars shows so, the props the rest of them. Prints, for the props and the
characters apart, ours over the reference in each form: the sum over their reference pixels, and over 32 px blocks
(their 8 x 8 reference pixels' sums, at least 8 of them) the 10th, 50th and 90th percentiles and the median |off|.
With --png, a grayscale map of which is which (white the characters, grey the props, black the rest).

usage: props_reference.py <prefix> [--png out.png]
"""

import argparse

import numpy as np


def read_pfm(path):
    with open(path, "rb") as f:
        kind = f.readline().strip()
        width, height = (int(x) for x in f.readline().split())
        scale = float(f.readline())
        data = np.frombuffer(f.read(), "<f4" if scale < 0 else ">f4")
    channels = 3 if kind == b"PF" else 1
    return np.flipud(data.reshape(height, width, channels)).astype(np.float64)


def luminance(rgb):
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("prefix")
    parser.add_argument("--png")
    args = parser.parse_args()
    p = args.prefix
    kind_all = read_pfm(p + "_mean_kindall.pfm")[..., 0]
    kind_chars = read_pfm(p + "_mean_kindchars.pfm")[..., 0]
    level = np.median(kind_all[kind_all > 0])  # a character's pixel: 500 x the exposure (detail pixels twice that)

    def near(v):
        return np.abs(v - level) < 0.01 * level

    dynamic = near(kind_all)
    characters = dynamic & near(kind_chars)
    props = dynamic & ~characters
    print(
        f"the characters and props {dynamic.sum()} pixels: the characters {characters.sum()}, the props {props.sum()}"
    )
    ref = luminance(read_pfm(p + "_reference.pfm"))
    step = 4
    rh, rw = ref.shape
    ys = np.arange(rh) * step + step // 2
    xs = np.arange(rw) * step + step // 2
    forms = {"the characters' pass (today)": "addon0", "the environment's (characters alone)": "addon0chars"}
    means = {name: luminance(read_pfm(p + "_mean_" + f + ".pfm"))[np.ix_(ys, xs)] for name, f in forms.items()}
    for who, mask in (("the props", props), ("the characters", characters)):
        m = mask[np.ix_(ys, xs)] & (ref > 0)
        for name, ours in means.items():
            m2 = m & (ours > 0)
            total = ours[m2].sum() / max(ref[m2].sum(), 1e-12)
            # 8 x 8 reference pixels a block (32 px), at least 8 of them the kind's
            ratios = []
            for by in range(0, rh, 8):
                for bx in range(0, rw, 8):
                    b = m2[by : by + 8, bx : bx + 8]
                    if b.sum() >= 8:
                        ratios.append(ours[by : by + 8, bx : bx + 8][b].sum() / ref[by : by + 8, bx : bx + 8][b].sum())
            r = np.array(ratios) - 1
            print(
                f"  {who}, {name}: {m2.sum()} reference pixels, ours over the reference {total:.3f}; in {len(r)} "
                f"blocks minus 1 at the 10th, 50th, 90th {np.percentile(r, 10):+.3f} {np.percentile(r, 50):+.3f} "
                f"{np.percentile(r, 90):+.3f}, |off| median {np.median(np.abs(r)):.3f}, 90th "
                f"{np.percentile(np.abs(r), 90):.3f}"
            )
    if args.png:
        from PIL import Image

        img = np.where(characters, 255, np.where(props, 128, 0)).astype(np.uint8)
        Image.fromarray(img).save(args.png)
        print("written", args.png)


if __name__ == "__main__":
    main()
