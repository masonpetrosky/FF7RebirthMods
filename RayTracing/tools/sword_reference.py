"""Cloud's sword's reflections against the path-traced specular reference on capture 9367 (session 87: "Cloud's
sword seems a little matte").

sword_reference.py <prefix> [--png out.png]
  <prefix>_specular.bin   probes_test --specular-reference <prefix> (float32 x 8 a reference pixel, every fourth pixel
                          each way at 4 i + 2, 4 j + 2, rows of 480: the light, pre-exposed rgb, then the roughness, the
                          second run's light, 1 where the tests' scene holds the pixel)
  <prefix>_<form>.bin     probes_test --reflections <prefix> (float32 rgb a reference pixel, the same units): rr_form1
                          (every ray traced, one hit) and rr_char_far (the game's form: on the characters 3 rays to
                          100 cm, the cascades' far field past it)
  <prefix>_game.bin       composite_test --specular-out (float32 rgb a pixel of the 1920 x 1080 view: the game's)
The sword: the 9367 view's box x 850-960, y 500-920 where G-buffer B's metallic (byte 2, as probes_test --sword-test
reads it) is over half. For each form against the reference on those pixels: the sum's ratio; each pixel's ratio at
the 10th, 50th and 90th percentiles; and the contrast along the blade, the spread of log2 luminance (its 10th to 90th
percentile), which is what reads as matte when it is small. With --png, a sheet of the box at the reference's
resolution, 4x: the reference, each form (luminance, one log scale: white 4x the reference's 90th percentile, black
1/64 of it) and the metallic mask.
"""
import argparse
import os

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GB_B = os.path.join(ROOT, "captures", "composite_f9367", "eid_24334", "tex2298_s0_m0.bin")
W, H, STEP = 1920, 1080, 4
RW, RH = W // STEP, H // STEP
BOX = (850, 500, 960, 920)


def lum(rgb):
    return rgb[..., 0] * 0.2126 + rgb[..., 1] * 0.7152 + rgb[..., 2] * 0.0722


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("prefix")
    parser.add_argument("--png")
    args = parser.parse_args()
    p = args.prefix
    ref8 = np.fromfile(p + "_specular.bin", "<f4").reshape(RH, RW, 8)
    ref = lum(ref8[..., 0:3])
    ref2 = lum(ref8[..., 4:7])
    gb = np.fromfile(GB_B, np.uint8)[:W * H * 4].reshape(H, W, 4)
    ys = np.arange(RH) * STEP + 2
    xs = np.arange(RW) * STEP + 2
    metallic = gb[..., 2][np.ix_(ys, xs)] / 255.0
    inbox = np.zeros((RH, RW), bool)
    x0, y0, x1, y1 = BOX
    inbox[(ys >= y0)[:, None] & (ys < y1)[:, None] & (xs >= x0)[None, :] & (xs < x1)[None, :]] = True
    sword = inbox & (metallic > 0.5) & (ref > 0)
    forms = {}
    for name in ("rr_form1", "rr_char_far"):
        path = p + "_" + name + ".bin"
        if os.path.exists(path):
            forms[name] = lum(np.fromfile(path, "<f4").reshape(RH, RW, 3))
    if os.path.exists(p + "_game.bin"):
        game = np.fromfile(p + "_game.bin", "<f4").reshape(H, W, 3)
        forms["game"] = lum(game)[np.ix_(ys, xs)]
    print(f"the sword: {sword.sum()} reference pixels; the reference's two runs agree to "
          f"{np.median(np.abs(ref2[sword] / ref[sword] - 1)):.3f} at the median pixel")

    def contrast(v):
        lv = np.log2(np.maximum(v, 1e-6))
        return np.percentile(lv, 90) - np.percentile(lv, 10)

    print(f"  the reference: mean {ref[sword].mean():.4f}, contrast (log2, 10th to 90th) {contrast(ref[sword]):.2f}")
    for name, v in forms.items():
        r = v[sword] / ref[sword]
        print(f"  {name}: mean {v[sword].mean():.4f}, over the reference by the sum {v[sword].sum() / ref[sword].sum():.3f}, "
              f"each pixel at the 10th, 50th, 90th {np.percentile(r, 10):.3f} {np.percentile(r, 50):.3f} "
              f"{np.percentile(r, 90):.3f}; contrast {contrast(v[sword]):.2f}; "
              f"its log2 luminance against the reference's correlates {np.corrcoef(np.log2(np.maximum(v[sword], 1e-6)), np.log2(ref[sword]))[0, 1]:.3f}")
    if args.png:
        from PIL import Image
        bx0, by0, bx1, by1 = (x0 - 2) // STEP, (y0 - 2) // STEP, (x1 - 2) // STEP + 1, (y1 - 2) // STEP + 1
        top = np.percentile(ref[sword], 90) * 4

        def tile(v):
            t = np.log2(np.maximum(v[by0:by1, bx0:bx1], 1e-9) / top) / 6 + 1  # 0 at 1/64 of top, 1 at top
            return (np.clip(t, 0, 1) * 255).astype(np.uint8)

        tiles = [tile(ref)] + [tile(v) for v in forms.values()]
        tiles.append((sword[by0:by1, bx0:bx1] * 255).astype(np.uint8))
        sheet = np.concatenate([np.pad(t, ((0, 0), (0, 2))) for t in tiles], 1)
        Image.fromarray(sheet).resize((sheet.shape[1] * 4, sheet.shape[0] * 4), Image.NEAREST).save(args.png)
        print("written", args.png, "(the reference, " + ", ".join(forms) + ", the mask)")


if __name__ == "__main__":
    main()
