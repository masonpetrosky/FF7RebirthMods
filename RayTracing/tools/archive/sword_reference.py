"""Cloud's sword's reflections against the path-traced specular reference on a capture (session 87: "Cloud's sword
seems a little matte"): 9367 by default, The Hold's bar (8760) with --gbuffer-b and --box.

sword_reference.py <prefix> [--png out.png] [--gbuffer-b <G-buffer B texels>] [--box x0,y0,x1,y1] [--blade y0,y1]
  <prefix>_specular.bin   probes_test --specular-reference <prefix> (float32 x 8 a reference pixel, every fourth pixel
                          each way at 4 i + 2, 4 j + 2, rows of 480: the light, pre-exposed rgb, then the roughness, the
                          second run's light, 1 where the tests' scene holds the pixel)
  <prefix>_<form>.bin     probes_test --reflections <prefix> (float32 rgb a reference pixel, the same units): rr_form1
                          (every ray traced, one hit), rr_char_far (build 55's form: on the characters 3 rays to
                          100 cm, the cascades' far field past it), rr_char_glossy (build 56's: their glossy and
                          metal parts' 3 rays all the way) and rr_char_traced (every part's all the way);
                          <prefix>_<form>_sd.bin each pixel's deviation over 32 frames (float32), its noise
  <prefix>_game.bin       composite_test --specular-out (float32 rgb a pixel of the 1920 x 1080 view: the game's)
The sword: the box (9367's x 850-960, y 500-920 by default; 8760's is 820,420,980,890) where G-buffer B's metallic
(byte 2, as probes_test --sword-test reads it) is over half; --blade the rows of its blade alone (9367's 640,910 by
default; 8760's 530,890), reported apart, where the reference's own noise is checked first: its two runs' log2
luminance correlated per pixel and in blocks of 8 and 16 pixels (on 9367's blade 0.27 a pixel: there the reference's
glints are its own noise and only the 16 px blocks compare). For each form against the reference on those pixels: the sum's ratio; each pixel's ratio at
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
    parser.add_argument("--gbuffer-b", default=GB_B)
    parser.add_argument("--box", default=",".join(map(str, BOX)))
    parser.add_argument("--blade", default="640,910")
    args = parser.parse_args()
    p = args.prefix
    ref8 = np.fromfile(p + "_specular.bin", "<f4").reshape(RH, RW, 8)
    ref = lum(ref8[..., 0:3])
    ref2 = lum(ref8[..., 4:7])
    gb = np.fromfile(args.gbuffer_b, np.uint8)[:W * H * 4].reshape(H, W, 4)
    ys = np.arange(RH) * STEP + 2
    xs = np.arange(RW) * STEP + 2
    metallic = gb[..., 2][np.ix_(ys, xs)] / 255.0
    inbox = np.zeros((RH, RW), bool)
    x0, y0, x1, y1 = map(int, args.box.split(","))
    inbox[(ys >= y0)[:, None] & (ys < y1)[:, None] & (xs >= x0)[None, :] & (xs < x1)[None, :]] = True
    sword = inbox & (metallic > 0.5) & (ref > 0)
    forms = {}
    for name in ("rr_form1", "rr_char_far", "rr_char_glossy", "rr_char_traced"):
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
    by0_, by1_ = map(int, args.blade.split(","))
    blade = sword & ((ys >= by0_) & (ys < by1_))[:, None] & (ref2 > 0)
    la, lb = np.log2(ref[blade]), np.log2(ref2[blade])
    print(f"the blade (rows {by0_}-{by1_}): {blade.sum()} reference pixels; the reference's two runs' log2 correlate "
          f"{np.corrcoef(la, lb)[0, 1]:.3f} a pixel")
    for name in forms:
        path = p + "_" + name + "_sd.bin"
        if name != "game" and os.path.exists(path):
            sd = np.fromfile(path, "<f4").reshape(RH, RW)[blade]
            mean = forms[name][blade]
            rel = sd / np.maximum(mean, 1e-9)
            print(f"  {name}: a frame's deviation over its mean on the blade, median {np.median(rel):.3f}, 90th "
                  f"{np.percentile(rel, 90):.3f}")
    for k in (2, 4):
        hh, ww = RH // k * k, RW // k * k

        def blocks(v, hh=hh, ww=ww, k=k):
            return (v * blade)[:hh, :ww].reshape(hh // k, k, ww // k, k).sum((1, 3))

        whole = blocks(np.ones_like(ref)) == k * k
        if whole.sum() < 3:
            continue
        ba, bb = blocks(ref)[whole] / (k * k), blocks(ref2)[whole] / (k * k)
        line = (f"  blocks of {k * STEP} px ({whole.sum()} whole): the reference's runs correlate "
                f"{np.corrcoef(np.log2(ba), np.log2(bb))[0, 1]:.3f}, contrast {contrast(ba):.2f} / {contrast(bb):.2f}, "
                f"mean {(ba.mean() + bb.mean()) / 2:.5f}")
        for name, v in forms.items():
            bv = blocks(v)[whole] / (k * k)
            line += f"; {name} contrast {contrast(bv):.2f}, mean over the reference's {bv.sum() / ((ba + bb) / 2).sum():.3f}"
        print(line)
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
        Image.fromarray(sheet).resize((sheet.shape[1] * 4, sheet.shape[0] * 4), Image.Resampling.NEAREST).save(args.png)
        print("written", args.png, "(the reference, " + ", ".join(forms) + ", the mask)")


if __name__ == "__main__":
    main()
