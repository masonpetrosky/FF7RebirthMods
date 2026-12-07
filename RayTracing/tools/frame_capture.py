"""Decodes and analyses native in-addon swapchain captures (src/frame_capture.hpp).

Reads <step>.raw + <step>.json from a session folder (supporting R10G10B10A2_UNORM HDR10 PQ,
R16G16B16A16_FLOAT scRGB, and 8-bit sRGB), converts to linear BT.709 scRGB (1.0 = 80 nits, matching
FF7RebirthMods/tools/noise_session.py) and ST.2084 PQ luminance, and writes per-step:
  <step>_frame0.png   first frame tone-mapped to SDR (203 nits white, extended Reinhard to 1000 nits)
  <step>_mean.png     temporal mean in SDR
  <step>_flicker.png  per-pixel temporal std of PQ luminance (0.04 PQ = white)
  <step>_mean.npy     float32 linear BT.709 scRGB mean (H, W, 3)
  <step>_std.npy      float16 PQ temporal std (H, W)

Usage:
  python tools/frame_capture.py captures/session60 [step1 step2 ...]
"""
import json
import os
import sys

import numpy as np
from PIL import Image

DXGI_R16G16B16A16_FLOAT = 10
DXGI_R10G10B10A2_UNORM = 24
DXGI_R8G8B8A8_UNORM = 28
DXGI_R8G8B8A8_UNORM_SRGB = 29
DXGI_B8G8R8A8_UNORM = 87
DXGI_B8G8R8A8_UNORM_SRGB = 91

FLICKER_WHITE = 0.04

M1 = 0.1593017578125
M2 = 78.84375
C1 = 0.8359375
C2 = 18.8515625
C3 = 18.6875


def pq_encode(nits):
    y = np.clip(nits / 10000.0, 0.0, 1.0)
    yp = np.power(y, M1)
    return np.power((C1 + C2 * yp) / (1.0 + C3 * yp), M2)


def pq_decode_nits(v):
    p = np.power(np.clip(v, 0.0, 1.0), 1.0 / M2)
    num = np.maximum(p - C1, 0.0)
    den = np.maximum(C2 - C3 * p, 1e-12)
    return 10000.0 * np.power(num / den, 1.0 / M1)


PQ10_TO_NITS = pq_decode_nits(np.arange(1024, dtype=np.float64) / 1023.0).astype(np.float32)


def bt2020_to_bt709(rgb2020):
    r = rgb2020[..., 0]
    g = rgb2020[..., 1]
    b = rgb2020[..., 2]
    out = np.empty_like(rgb2020)
    out[..., 0] = 1.6604910 * r - 0.5876411 * g - 0.0728499 * b
    out[..., 1] = -0.1245505 * r + 1.1328999 * g - 0.0083494 * b
    out[..., 2] = -0.0181508 * r - 0.1005789 * g + 1.1187297 * b
    return out


def srgb_to_linear(v):
    return np.where(v <= 0.04045, v / 12.92, np.power((v + 0.055) / 1.055, 2.4))


def to_sdr(rgb_scrgb):
    """scRGB (1.0 = 80 nits) to SDR sRGB: white 203 nits, extended Reinhard to 1000 nits."""
    nits = np.maximum(rgb_scrgb, 0.0) * 80.0
    x = nits / 203.0
    white = 1000.0 / 203.0
    mapped = np.clip(x * (1.0 + x / (white * white)) / (1.0 + x), 0.0, 1.0)
    srgb = np.where(mapped <= 0.0031308, 12.92 * mapped, 1.055 * np.power(mapped, 1.0 / 2.4) - 0.055)
    return (np.clip(srgb, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8)


def gray(values, white):
    return Image.fromarray((np.clip(values / white, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8))


def decode_frame_to_scrgb(buf, w, h, fmt, color_space):
    """Returns float32 (H, W, 3) linear BT.709 scRGB (1.0 = 80 nits)."""
    if fmt == DXGI_R16G16B16A16_FLOAT:
        rgb = np.frombuffer(buf, np.float16).reshape(h, w, 4)[..., :3].astype(np.float32)
        if color_space == "hdr10_pq":
            return bt2020_to_bt709(pq_decode_nits(rgb)) / 80.0
        return rgb
    if fmt == DXGI_R10G10B10A2_UNORM:
        u = np.frombuffer(buf, np.uint32).reshape(h, w)
        if color_space == "hdr10_pq":
            rgb2020 = np.empty((h, w, 3), dtype=np.float32)
            rgb2020[..., 0] = PQ10_TO_NITS[u & 0x3FF]
            rgb2020[..., 1] = PQ10_TO_NITS[(u >> 10) & 0x3FF]
            rgb2020[..., 2] = PQ10_TO_NITS[(u >> 20) & 0x3FF]
            return bt2020_to_bt709(rgb2020) * (1.0 / 80.0)
        rgb = np.empty((h, w, 3), dtype=np.float32)
        rgb[..., 0] = (u & 0x3FF) * (1.0 / 1023.0)
        rgb[..., 1] = ((u >> 10) & 0x3FF) * (1.0 / 1023.0)
        rgb[..., 2] = ((u >> 20) & 0x3FF) * (1.0 / 1023.0)
        return srgb_to_linear(rgb)
    if fmt in (DXGI_R8G8B8A8_UNORM, DXGI_R8G8B8A8_UNORM_SRGB, DXGI_B8G8R8A8_UNORM, DXGI_B8G8R8A8_UNORM_SRGB):
        rgba = np.frombuffer(buf, np.uint8).reshape(h, w, 4)
        rgb = rgba[..., :3].astype(np.float32) * (1.0 / 255.0)
        if fmt in (DXGI_B8G8R8A8_UNORM, DXGI_B8G8R8A8_UNORM_SRGB):
            rgb = rgb[..., ::-1]
        return srgb_to_linear(rgb)
    raise ValueError(f"unsupported dxgi_format {fmt} (color_space={color_space})")


def iter_frames_scrgb(folder, step_name):
    meta_path = os.path.join(folder, f"{step_name}.json")
    raw_path = os.path.join(folder, f"{step_name}.raw")
    with open(meta_path, encoding="utf-8") as f:
        meta = json.load(f)
    w, h = meta["width"], meta["height"]
    bpp = meta["bytes_per_pixel"]
    fmt = meta["dxgi_format"]
    cs = meta.get("color_space", "unknown")
    frame_bytes = w * h * bpp
    n = os.path.getsize(raw_path) // frame_bytes
    with open(raw_path, "rb") as f:
        for _ in range(n):
            yield decode_frame_to_scrgb(f.read(frame_bytes), w, h, fmt, cs), meta


def analyse_step(folder, step_name):
    mean_rgb = None
    mean_pq = None
    m2 = None
    n = 0
    meta = None
    for frame, m in iter_frames_scrgb(folder, step_name):
        meta = m
        if n == 0:
            mean_rgb = np.zeros_like(frame, dtype=np.float64)
            mean_pq = np.zeros(frame.shape[:2], dtype=np.float64)
            m2 = np.zeros(frame.shape[:2], dtype=np.float64)
            Image.fromarray(to_sdr(frame)).save(os.path.join(folder, f"{step_name}_frame0.png"))
        mean_rgb += frame
        nits = np.maximum(0.2126 * frame[..., 0] + 0.7152 * frame[..., 1] + 0.0722 * frame[..., 2], 0.0) * 80.0
        v = pq_encode(nits)
        n += 1
        d = v - mean_pq
        mean_pq += d / n
        m2 += d * (v - mean_pq)
    if n == 0 or mean_rgb is None or m2 is None or meta is None:
        print(f"  {step_name}: 0 frames")
        return
    mean_rgb = (mean_rgb / n).astype(np.float32)
    std = np.sqrt(m2 / max(n - 1, 1)).astype(np.float32) if n > 1 else np.zeros(mean_rgb.shape[:2], dtype=np.float32)
    np.save(os.path.join(folder, f"{step_name}_mean.npy"), mean_rgb)
    np.save(os.path.join(folder, f"{step_name}_std.npy"), std.astype(np.float16))
    Image.fromarray(to_sdr(mean_rgb)).save(os.path.join(folder, f"{step_name}_mean.png"))
    if n > 1:
        gray(std, FLICKER_WHITE).save(os.path.join(folder, f"{step_name}_flicker.png"))
    print(
        f"  {step_name:16s} {n:2d} frames  {meta['width']}x{meta['height']} fmt={meta['dxgi_format']} "
        f"({meta.get('color_space')})  PQ std med={np.median(std):.5f} mean={std.mean():.5f} "
        f"p99={np.percentile(std, 99):.5f}"
    )


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    folder = sys.argv[1]
    if len(sys.argv) > 2:
        steps = sys.argv[2:]
    else:
        manifest = os.path.join(folder, "capture_manifest.json")
        if os.path.exists(manifest):
            with open(manifest, encoding="utf-8") as f:
                steps = [s["name"] for s in json.load(f).get("steps", [])]
        else:
            steps = sorted(
                os.path.splitext(p)[0]
                for p in os.listdir(folder)
                if p.endswith(".json") and p != "capture_manifest.json"
            )
    if not steps:
        sys.exit(f"no capture steps found in {folder}")
    for step in steps:
        analyse_step(folder, step)


if __name__ == "__main__":
    main()
