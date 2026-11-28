"""Our lamps' units against the game's own lighting (docs/plan.md, stage 6, "Reflections indoors").

lamp_units.py <target folder> <composite eid folder> <lights folder> [--png <file>]
  target folder: tools/rdc_target_before.py's on the first lamp's draw and the sun's (scene colour just before each:
                 the difference is what the lamp draws between them added, pre-exposed), e.g. captures/lampunits_f9367
  composite eid folder: the composite's dump (its depth, G-buffers A, B, C and View_* values in state.txt), e.g.
                 captures/composite_f9367/eid_24365
  lights folder: tools/rdc_lights.py's (uniforms_e<eid>.bin, lights.json), e.g. captures/lights_f9367
For every pixel of a rough, non-metal, default-lit surface: the game's lamps' light (the scene colour the lamp draws
added, over the View's pre-exposure) against our formula for their diffuse light (src/lamps.hlsli, LampsOverPi, with
the diffuse colour over pi: Color x window x spot x N.L / max(1, d^2) x base colour (1 - metallic) / pi, unshadowed,
every lamp of the folder), printed as the ratio's percentiles over the pixels ours lights; the game's specular and its
shadows make single pixels differ, the median is the units' check.
"""
import json
import os
import struct
import sys

import numpy as np

W, H = 1920, 1080
args = sys.argv[1:]
png = None
if "--png" in args:
    k = args.index("--png")
    png = args[k + 1]
    del args[k:k + 2]
targets, comp, lights = args


def half_rgba(path):
    return np.fromfile(path, np.float16).reshape(H, W, 4).astype(np.float32)


def tex(name):
    for line in open(os.path.join(comp, "state.txt"), encoding="utf-8"):
        if "SRV %s" % name in line:
            return line.split("[0] tex")[1].split()[0]
    raise KeyError(name)


def view(name):
    for line in open(os.path.join(comp, "state.txt"), encoding="utf-8"):
        s = line.strip()
        if s.startswith(name + " = "):
            return np.array([float(v) for v in s.split(" = ")[1].split(",")])
    raise KeyError(name)


before = half_rgba(os.path.join(targets, "target_21783_before.bin"))
after = half_rgba(os.path.join(targets, "target_23925_before.bin"))
pre_exposure = view("View_PreExposure")[0]
game = (after - before)[..., :3] / pre_exposure

depth = np.fromfile(os.path.join(comp, "tex%s_s0_m0.bin" % tex("SceneDepthTexture")), np.float32).reshape(H, W, 2)[..., 0]
a = np.fromfile(os.path.join(comp, "tex%s_s0_m0.bin" % tex("GBufferATexture")), np.uint32).reshape(H, W)
normal = np.stack([(a & 1023) / 1023.0, ((a >> 10) & 1023) / 1023.0, ((a >> 20) & 1023) / 1023.0], -1) * 2 - 1
normal /= np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6)
b = np.fromfile(os.path.join(comp, "tex%s_s0_m0.bin" % tex("GBufferBTexture")), np.uint8).reshape(H, W, 4)  # B G R A
metallic, roughness, model = b[..., 2] / 255.0, b[..., 0] / 255.0, (np.round(b[..., 3] / 255.0 * 255).astype(int) & 15)
c = np.fromfile(os.path.join(comp, "tex%s_s0_m0.bin" % tex("GBufferCTexture")), np.uint8).reshape(H, W, 4)[..., [2, 1, 0]]
srgb = c / 255.0
base = np.where(srgb <= 0.04045, srgb / 12.92, ((srgb + 0.055) / 1.055) ** 2.4)
diffuse = base * (1 - metallic[..., None])

m = view("View_SVPositionToTranslatedWorld").reshape(4, 4)
pre = view("View_PreViewTranslation")
ys, xs = np.mgrid[0:H, 0:W]
p = np.stack([xs + 0.5, ys + 0.5, depth, np.ones_like(depth)], -1) @ m
world = p[..., :3] / p[..., 3:4] - pre

ours = np.zeros((H, W, 3), np.float32)
n_lamps = 0
seen = []
for name in sorted(os.listdir(lights)):
    if not name.startswith("uniforms_e"):
        continue
    raw = open(os.path.join(lights, name), "rb").read()
    entry = next(e for e in json.load(open(os.path.join(lights, "lights.json"))) if "uniforms_e%d.bin" % e["eid"] == name)
    u = entry["ps_DeferredLightUniforms"]
    pos = np.array(u["DeferredLightUniforms_Position"], np.float64)
    if not 21783 <= entry["eid"] < 23925:  # the lamps drawn between the two targets
        continue
    inv_r = u["DeferredLightUniforms_InvRadius"][0]
    color = np.array(u["DeferredLightUniforms_Color"], np.float64)
    direction = np.array(u["DeferredLightUniforms_Direction"], np.float64)
    spot = u["DeferredLightUniforms_SpotAngles"]
    src = u["DeferredLightUniforms_SourceRadius"][0]
    if not inv_r or inv_r <= 0 or not np.any(color > 0):
        continue
    key = (tuple(np.round(pos)), round(1 / inv_r, 1))
    if key in seen:
        continue
    seen.append(key)
    n_lamps += 1
    to = pos - world
    d2 = np.sum(to * to, -1)
    x = d2 * inv_r * inv_r
    window = np.clip(1 - x * x, 0, 1) ** 2
    l = to / np.sqrt(np.maximum(d2, 1e-8))[..., None]
    nol = np.clip(np.sum(normal * l, -1), 0, None)
    s = np.ones_like(d2)
    if spot[0] > -2:
        s = np.clip((np.sum(l * direction, -1) - spot[0]) * spot[1], 0, 1) ** 2
    e = window * s * nol / np.maximum(1.0, d2)
    e[(x >= 1) | (d2 < (src or 0) ** 2)] = 0
    ours += (e[..., None] * color[None, None, :]).astype(np.float32)
ours *= diffuse / np.pi

lum = lambda v: 0.2126 * v[..., 0] + 0.7152 * v[..., 1] + 0.0722 * v[..., 2]
g, o = lum(game), lum(ours)
mask = (depth > 0) & (metallic < 0.1) & (roughness > 0.5) & (model == 1) & (o > np.percentile(o[o > 0], 20))
r = g[mask] / o[mask]
print("lamps %d; pixels %d (rough non-metal default-lit, ours lit); the game's lamp light over ours at the 10th, 25th, "
      "50th, 75th, 90th percentiles: %s; over all those pixels %.3f"
      % (n_lamps, mask.sum(), np.round(np.percentile(r, [10, 25, 50, 75, 90]), 3), g[mask].sum() / o[mask].sum()))
if png:
    from PIL import Image
    ratio = np.zeros((H, W))
    ratio[mask] = np.log2(np.clip(g[mask] / o[mask], 1 / 16, 16))
    img = np.where(mask, 128 + ratio * 32, 0).clip(0, 255).astype(np.uint8)
    Image.fromarray(img[::2, ::2]).save(png)
