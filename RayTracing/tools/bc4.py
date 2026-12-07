"""BC4_UNORM decoding (one channel, 4x4 blocks of 8 bytes) for the masks tools/rdc_textures.py saves.

bc4.py FOLDER [ID ...]   prints each saved texture's mip 0 statistics: smallest and largest value, the share of
                         texels at least 0.5, and writes tex<id>.png (mip 0 as grayscale) beside it.
As a module: decode(data, width, height) -> uint8 array (height, width).
"""
import json
import os
import sys

import numpy as np


def palette(r0, r1):
    r0 = r0.astype(np.int32)
    r1 = r1.astype(np.int32)
    p = np.zeros(r0.shape + (8,), np.int32)
    p[..., 0], p[..., 1] = r0, r1
    gt = r0 > r1
    for i in range(1, 7):  # r0 > r1: six interpolated values
        p[..., i + 1] = np.where(gt, ((7 - i) * r0 + i * r1 + 3) // 7, p[..., i + 1])
    for i in range(1, 5):  # else: four interpolated values, then 0 and 255
        p[..., i + 1] = np.where(gt, p[..., i + 1], ((5 - i) * r0 + i * r1 + 2) // 5)
    p[..., 6] = np.where(gt, p[..., 6], 0)
    p[..., 7] = np.where(gt, p[..., 7], 255)
    return p


def decode(data, width, height):
    bw, bh = max(1, (width + 3) // 4), max(1, (height + 3) // 4)
    blocks = np.frombuffer(data, np.uint8)[: bw * bh * 8].reshape(bh, bw, 8)
    pal = palette(blocks[..., 0], blocks[..., 1])
    bits = np.zeros((bh, bw), np.uint64)
    for i in range(6):
        bits |= blocks[..., 2 + i].astype(np.uint64) << np.uint64(8 * i)
    out = np.zeros((bh * 4, bw * 4), np.uint8)
    for t in range(16):
        idx = ((bits >> np.uint64(3 * t)) & np.uint64(7)).astype(np.int64)
        val = np.take_along_axis(pal, idx[..., None], axis=-1)[..., 0]
        out[t // 4::4, t % 4::4] = val.astype(np.uint8)
    return out[:height, :width]


def main():
    folder = sys.argv[1]
    ids = sys.argv[2:] or sorted(f[3:-5] for f in os.listdir(folder)
                                 if f.startswith("tex") and f.endswith(".json") and f[3:-5].isdigit())
    from PIL import Image
    for rid in ids:
        info = json.load(open(os.path.join(folder, "tex%s.json" % rid)))
        if not info["format"].startswith("BC4"):
            print(rid, "not BC4:", info["format"])
            continue
        img = decode(open(os.path.join(folder, "tex%s_mip0.bin" % rid), "rb").read(), info["width"], info["height"])
        Image.fromarray(img).save(os.path.join(folder, "tex%s.png" % rid))
        print(f"{rid:>7} {info['width']:5d}x{info['height']:<5d} min {img.min():3d} max {img.max():3d} "
              f"at least 0.5: {100.0 * (img >= 128).mean():5.1f}%")


if __name__ == "__main__":
    main()
