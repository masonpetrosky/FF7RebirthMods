"""The game's direct light, ours (docs/plan.md, stage 7, build 66): each light draw's light computed in numpy as the
game's deferred light pixel shaders compute it (9367's 5101 the lamps, 165072 the lamps with a light texture, 165067
the sun; transcribed from their DXIL: docs/recon.md, "The game's light shaders"), against what the game's light draws
added to scene colour. src/direct/direct_light.hlsli is the same in HLSL.

direct_light.py <capture or replay_scene.py lighting.json> [--what lamps|sun] [--no-ao] [--no-contact] [--png <file>] [--save <file.npy>]
                [--hlsl <prefix>]
  capture: 9367 (the deck's lamps), 8760 (the bar) or 8775 (Kalm): the dumps each reads are named in CAPTURES below
  --what   lamps (default): the light draws before the sun's, every one (a lamp drawn twice counts twice; none of
           them shadowed: where their bit 0x20000 is set they read the 1x1 white dummy). sun: the sun's draw, with its
           light attenuation.
  --no-ao  without the micro-shadows the screen-space AO and G-buffer C's AO give
  --no-contact  without the eye's contact shadow (the game's screen-space march; our rays take its place)
  --hlsl   check 3 of build 66: src/direct/direct_light.hlsli's light as tests/local_shadow_test.cpp --direct wrote it
           (<prefix>_lamps.f32 the lamps before the sun, <prefix>_sun.f32 the sun unshadowed) against this one
           without the eye's contact shadow, pixel by pixel, G-buffer C decoded as the GPU decodes it
           (<prefix>_srgb.f32, the test's measure); and with <prefix>_shadowed.f32, <prefix>_tiles.png: the shadowed
           lamps' light, the game's | ours through our rays | per 64 px tile the game's over ours (grey 1, a stop each
           64 levels; black: too little light)
  --save   the game's light and ours (diffuse with its omnidirectional part, specular) as float32 [3, H, W, 3], and
           the shading model as <file>.model.npy
The game's light is the scene colour the draws added over the View's pre-exposure. Printed per shading model (G-buffer
B's alpha & 15): the game's over ours at percentiles over the pixels ours lights above a floor (the sun: where its
attenuation is 1), and the share of ours that is specular.
"""

import json
import os
import sys
from typing import Any

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
import shared_python  # noqa: F401

# isort: split
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
CAP = os.path.join(HERE, "..", "captures")
W, H = 1920, 1080

CAPTURES: dict[str, dict[str, Any]] = {
    # lights folder (tools/rdc_lights.py); the light draws' dumps (tools/rdc_meshdispatch.py with RDC_SAVETEX=1 on the
    # first lamp's draw and the sun's: G-buffers, View, attenuation, AO, HZB, blue noise, the thin-film table; and in
    # source_textures/ the light texture, ../../tools/rdc_scripts/rdc_texdump.py with RDC_EXR=1); the scene colour dumps
    # (tools/rdc_target_before.py); scene colour's first lamp draw and the sun's (only the lamps' pixel shaders and
    # the sun's write scene colour between them: tools/rdc_writers.py); the shader of the lamps with a light texture.
    "9367": dict(
        lights="lights_f9367",
        draws="lightdraws_f9367",
        targets="lampunits_f9367",
        first=21783,
        sun=23925,
        shaders=("shader5101", "shader165072"),
        textured="shader165072",
        last=24276,
    ),
    "8760": dict(
        lights="lights_f8760",
        draws="lightdraws_f8760",
        targets="lampunits_f8760",
        first=30997,
        sun=34971,
        shaders=("shader9079", "shader108248"),
        textured="shader108248",
    ),
    "8775": dict(
        lights="lights_f8775",
        draws="lightdraws_f8775",
        targets="lampunits_f8775",
        first=14287,
        sun=14481,
        shaders=("shader3996",),
        textured=None,
    ),
}

INV_PI = 0.318309873
LUM = np.array([0.212599993, 0.715200007, 0.0722000003])
DEFAULT_LIT, SKIN, SUBSURFACE_PROFILE, HAIR, CLOTH, EYE = 1, 3, 5, 7, 8, 9


def sat(x):
    return np.clip(x, 0.0, 1.0)


def pow5(x):
    return (x * x) * (x * x) * x


def unit(v):
    return v / np.sqrt(np.maximum(np.sum(v * v, -1, keepdims=True), 1e-30))


def half_rgba(path):
    return np.fromfile(path, np.float16).reshape(H, W, 4).astype(np.float64)


def bgra(path, h=H, w=W):
    """A B8G8R8A8 texture as float rgba."""
    return np.fromfile(path, np.uint8).reshape(h, w, 4)[..., [2, 1, 0, 3]].astype(np.float64) / 255.0


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


class Dump:
    """One draw's dump: its bound textures by reflection name, its constant buffers' values."""

    def __init__(self, folder):
        self.folder = folder
        self.state = open(os.path.join(folder, "state.txt"), encoding="utf-8").read().splitlines()
        # The pixel shader's constants: their buffer, type and byte offset (shader_Pixel.txt's cbuffer declarations).
        self.constants = {}
        buffer = None
        for line in open(os.path.join(folder, "shader_Pixel.txt"), encoding="utf-8", errors="replace"):
            words = line.split()
            if line.startswith("cbuffer "):
                buffer = words[1]
            elif buffer is not None and line.startswith("};"):
                buffer = None
            elif buffer is not None and "packoffset(" in line:
                kind, rest = words[0], line.split(None, 1)[1]
                name, count = rest.split(":")[0].strip(), 1
                if "[" in name:
                    name, count = name.split("[")[0], int(name.split("[")[1].rstrip("]"))
                self.constants[name] = (buffer, kind, int(line.split("packoffset(")[1].split(")")[0]), count)

    def tex(self, name, mip=0):
        for line in self.state:
            if "SRV %s " % name in line or "SRV SceneTexturesStruct_%s " % name in line:
                return os.path.join(self.folder, "tex%s_s0_m%d.bin" % (line.split("[0] tex")[1].split()[0], mip))
        raise KeyError(name)

    def view(self, name):
        """A constant's values as the shader reads them: from the bound buffer's bytes (cb_Pixel_<buffer>.bin) at its
        offset, where the pixel shader declares it; state.txt prints six digits only (the View's PreViewTranslation to
        0.01 cm, which moved a lamp's light at grazing pixels by 0.4% from the game's), its line only for the rest."""
        if name in self.constants:
            buffer, kind, offset, count = self.constants[name]
            n = {"float4x4": 16}.get(kind, int(kind[-1]) if kind[-1].isdigit() else 1)
            if count > 1:
                n = 4 * count  # an array: an element a 16-byte row
            raw = np.fromfile(os.path.join(self.folder, "cb_Pixel_%s.bin" % buffer.lstrip("$")), np.uint8)
            words = raw[offset : offset + 4 * n].view(np.int32 if kind.startswith(("int", "uint")) else np.float32)
            return words.astype(np.float64)
        for line in self.state:
            s = line.strip()
            if s.startswith(name + " = "):
                return np.array([float(v) for v in s.split(" = ")[1].strip(", ").split(",")])
        raise KeyError(name)

    def array(self, name):
        """A constant buffer array's rows (e.g. View_FogContextLightContext)."""
        return list(self.view(name).reshape(-1, 4))


def load_surface(d, srgb=None):
    """The G-buffer, the View and the tables as the light shaders read them (transcription 1.3, 1.4); `srgb` the GPU's
    decode of G-buffer C's sRGB bytes (256 floats), else the formula's."""
    s = {}
    depth = np.fromfile(d.tex("SceneDepthTexture"), np.float32).reshape(H, W, 2)[..., 0].astype(np.float64)
    a = np.fromfile(d.tex("GBufferATexture"), np.uint32).reshape(H, W)
    s["ga"] = np.stack(
        [(a & 1023) / 1023.0, ((a >> 10) & 1023) / 1023.0, ((a >> 20) & 1023) / 1023.0, (a >> 30) / 3.0], -1
    )
    s["gb"] = bgra(d.tex("GBufferBTexture"))
    gc = bgra(d.tex("GBufferCTexture"))
    # An sRGB view: linear rgb, alpha as stored.
    gc[..., :3] = srgb[np.round(gc[..., :3] * 255).astype(int)] if srgb is not None else srgb_to_linear(gc[..., :3])
    s["gc"] = gc
    s["gd"] = bgra(d.tex("GBufferDTexture"))
    s["ge"] = bgra(d.tex("GBufferETexture"))
    s["ssao"] = np.fromfile(d.tex("ScreenSpaceAOTexture"), np.uint8).reshape(H, W).astype(np.float64) / 255.0
    s["n"] = unit(s["ga"][..., :3] * 2 - 1)
    s["ne"] = unit(s["ge"][..., :3] * 2 - 1)
    s["gb_byte"] = np.round(s["gb"][..., 3] * 255).astype(int)
    s["model"] = s["gb_byte"] & 15
    m = d.view("View_SVPositionToTranslatedWorld").reshape(4, 4)
    s["pre"] = d.view("View_PreViewTranslation")
    ys, xs = np.mgrid[0:H, 0:W]
    p = np.stack([xs + 0.5, ys + 0.5, depth, np.ones_like(depth)], -1) @ m
    z = d.view("View_InvDeviceZToWorldZTransform")
    with np.errstate(divide="ignore", invalid="ignore"):
        s["world"] = p[..., :3] / p[..., 3:4] - s["pre"]
        s["v"] = unit(d.view("View_WorldCameraOrigin") - s["world"])
        s["scene_depth"] = depth * z[0] + z[1] + 1 / (depth * z[2] - z[3])
    s["depth"], s["xs"], s["ys"] = depth, xs, ys
    s["pre_exposure"] = d.view("View_PreExposure")[0]
    s["frame"] = int(d.view("View_StateFrameIndex")[0])
    s["world_to_clip"] = d.view("View_TranslatedWorldToClip").reshape(4, 4)
    s["view_to_clip"] = d.view("View_ViewToClip").reshape(4, 4)
    s["hzb_context"] = d.view("HZBCoordinateContext")
    s["hzb"] = np.fromfile(d.tex("ClosestHZBTexture"), np.float16).reshape(2048, 2048).astype(np.float64)
    s["noise"] = np.fromfile(d.tex("View_SpatiotemporalBlueNoiseVolumeTexture"), np.uint8).reshape(64, 128, 128, 4)
    s["thin_film"] = bgra(d.tex("View_ThinFilmTableTexture"), 32, 32)[..., :3]
    wet_mask = ((np.round(sat(s["ge"][..., 3]) * 255).astype(int) >> 4) & 15) * 0.0666666701
    s["wet"] = sat(
        wet_mask * float(d.view("View_WetnessIntensity")[0] > 0) + float(d.view("View_FogContextMediumIOR")[0] > 1)
    )
    return s


def light_of(entry):
    u = entry["ps_DeferredLightUniforms"]

    def g(k):
        return np.array(u["DeferredLightUniforms_" + k], np.float64)

    return dict(
        eid=entry["eid"],
        pos=g("Position"),
        inv_r=g("InvRadius")[0],
        color=g("Color"),
        dir=g("Direction"),
        tangent=g("Tangent"),
        spot=g("SpotAngles"),
        src_r=g("SourceRadius")[0],
        fade=g("DistanceFadeMAD"),
        bits=int(u["DeferredLightUniforms_LightContextBitField"][0]),
        shader=entry["ps"].split()[-1],
    )


# --- What the shading models share (transcription 1.8) ---


def wrap_nol(nol_raw, sr, falloff):
    """SphereHorizonCosWrap's Hermite form where the source's horizon cuts it, then max(0, .)."""
    if sr > 0:
        sin_a = np.sqrt(sat(sr * sr * falloff))
        wrapped = (np.maximum(-sin_a, nol_raw) + sin_a) ** 2 * (0.25 / np.maximum(sin_a, 1e-30))
        nol_raw = np.where(sin_a > np.maximum(9.99999975e-06, nol_raw), wrapped, nol_raw)
    return np.maximum(0.0, nol_raw)


def sphere_max_noh(nol_raw, nov, vol, sin_alpha):
    """SphereMaxNoH without the Newton step: (NoH, VoHc, NoVc)."""
    cos_a = np.sqrt(np.maximum(0.0, 1 - sin_alpha * sin_alpha))
    rol = nol_raw * 2 * nov - vol
    on = sin_alpha > 0
    snap = on & (rol >= cos_a)
    modify = on & ~(rol >= cos_a)
    r_inv = 1 / np.sqrt(np.maximum(9.99999975e-06, 1 - rol * rol)) * sin_alpha
    nolc = np.where(modify, r_inv * (nov - rol * nol_raw) + cos_a * nol_raw, nol_raw)
    volc = np.where(modify, r_inv * ((nov * nov * 2 - 1) - rol * vol) + cos_a * vol, vol)
    inv_len_h = 1 / np.sqrt(np.maximum(9.99999975e-06, volc * 2 + 2))
    noh = np.where(snap, 1.0, sat(inv_len_h * (nolc + nov)))
    voh = np.where(snap, np.abs(nov), np.minimum(inv_len_h * (volc + 1), 1.0))
    return noh, np.maximum(9.99999975e-06, voh), np.maximum(9.99999975e-06, np.abs(nov))


def energy(a, a2, sin_alpha, vohc):
    with np.errstate(divide="ignore", invalid="ignore"):
        e = 1 / ((sin_alpha * 0.25) * (sin_alpha + a * 3.0) * (1 / vohc) + a2) * a2
    return np.where(sin_alpha > 0, e, 1.0)


def ao_terms(ssao, gao):
    """The AO the micro-shadows take: (AOc, sqrt(1 - AOc))."""
    p, m = ssao * gao, np.minimum(ssao, gao)
    w = 1 - pow5((p + 1) - m)
    return pow5(w) * (p - m) + m, np.sqrt(np.maximum(0.0, (1 - m) - pow5(w) * (p - m)))


def k_r(r):
    return sat(1 - pow5(1 - sat(r * 3.5 - 0.5)))


def spec_ms(nol, novc, sqrt_one_minus_ao, kr):
    return sat(nol / np.maximum(0.00100000005, (1 - novc) ** 4 * sqrt_one_minus_ao * kr)) ** 2


def diff_ms(nol, sqrt_one_minus_ao):
    return sat(nol / np.maximum(0.00100000005, sqrt_one_minus_ao)) ** 2


def bilinear(table, u, v, wrap_u=False):
    """A bilinear sample of an [h, w, c] table at uv, clamped (u wrapped where asked)."""
    h, w = table.shape[:2]
    x, y = u * w - 0.5, np.clip(v * h - 0.5, 0, h - 1)
    if not wrap_u:
        x = np.clip(x, 0, w - 1)
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = (x - x0)[:, None], (y - y0)[:, None]
    x1, y1 = x0 + 1, np.minimum(y0 + 1, h - 1)
    x0, x1 = (x0 % w, x1 % w) if wrap_u else (x0, np.minimum(x1, w - 1))
    top = table[y0, x0] * (1 - fx) + table[y0, x1] * fx
    return top * (1 - fy) + (table[y1, x0] * (1 - fx) + table[y1, x1] * fx) * fy


def dfg_fit(r, x):
    """The game's fit of GGX's directional albedo at cosine x (r = max(0.04, roughness)): (E, B)."""
    with np.errstate(divide="ignore", invalid="ignore"):
        el = sat(((r * x + 0.0266916007) / (x + 0.466495007)) * np.power(r, (1 / r) * x))
        b = pow5(1 - x) * np.power(np.power(x, r * 4.77029991) * 2.36650991 + 0.0387331992, r)
    return np.maximum(9.99999997e-07, 1 - el), b


# --- The shading models (transcription 1.9-1.14): (diffuse, specular, omni) a pixel, before the light's colour ---


def default_lit(P, l, falloff, inv_dist, sr, shadow):
    r = np.maximum(0.0399999991, P["gb"][:, 2])
    a = r * r
    a2 = a * a
    nol_raw = np.sum(P["n"] * l, -1)
    nol = wrap_nol(nol_raw, sr, falloff)
    sin_alpha = sat(((1 - a) * sr) * inv_dist)
    noh, vohc, novc = sphere_max_noh(nol_raw, np.sum(P["n"] * P["v"], -1), np.sum(P["v"] * l, -1), sin_alpha)
    e_norm = energy(a, a2, sin_alpha, vohc)
    d = (noh * noh) * (a2 - 1) + 1
    vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc)
    gd = P["gd"]
    tf = bilinear(P["thin_film"], vohc, gd[:, 0]) - 0.5
    tf_strength = (sat(gd[:, 0] * 128.0) * 2.5) * sat(gd[:, 1])
    fc = pow5(1 - vohc)
    f0 = P["f0"]
    f90 = np.minimum(np.sum(f0, -1) * 16.6666679, 1.0)
    f = sat(((f90[:, None] - f0) * fc[:, None] + f0) + (tf * f0) * tf_strength[:, None])
    e, b = dfg_fit(r, nol)
    msc = ((1 / e) * (1 - e))[:, None] * f0 + 1
    kd = sat(1 - np.mean(msc * ((e - b)[:, None] * f0 + b[:, None]), -1))
    spec_s = (a2 * INV_PI * nol) / (d * d) * e_norm * vis
    aoc, sq = P["ao"]
    s_ms, d_ms = spec_ms(nol, novc, sq, k_r(r)), diff_ms(nol, sq)
    dc = P["diffuse_color"]
    specular = (spec_s * falloff)[:, None] * f * msc * np.minimum(shadow, s_ms)[:, None]
    diffuse = dc * ((1 - gd[:, 2]) * falloff * nol * INV_PI * kd * np.minimum(shadow, d_ms))[:, None]
    omni = dc * (gd[:, 2] * 0.0795774683 * falloff * kd * np.minimum(shadow, aoc))[:, None]
    return diffuse, specular, omni


def skin(P, l, falloff, inv_dist, sr, shadow):
    r1 = np.maximum(0.0399999991, P["gb"][:, 2] * 0.577000022)
    r2 = np.maximum(0.0399999991, P["gb"][:, 2])
    r = (r2 - r1) * 0.850000024 + r1
    nol_raw = np.sum(P["n"] * l, -1)
    nol = wrap_nol(nol_raw, sr, falloff)
    a = r * r
    sin_alpha = sat(((1 - a) * sr) * inv_dist)
    noh, vohc, novc = sphere_max_noh(nol_raw, np.sum(P["n"] * P["v"], -1), np.sum(P["v"] * l, -1), sin_alpha)
    a1, a_2 = r1 * r1, r2 * r2
    a2_1, a2_2 = a1 * a1, a_2 * a_2
    d1 = (a2_1 * INV_PI) * energy(a1, a2_1, sin_alpha, vohc) / ((noh * noh) * (a2_1 - 1) + 1) ** 2
    d2 = (a2_2 * INV_PI) / ((noh * noh) * (a2_2 - 1) + 1) ** 2 * energy(a_2, a2_2, sin_alpha, vohc)
    wet = P["wet"]
    f0 = 0.0465205647 - wet * 0.0401335284
    d = (d2 - d1) * 0.850000024 + d1
    vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc)
    facing = novc * (P["gd"][:, 0] - 1) + 1
    f = pow5(1 - vohc) * (np.minimum(2.32602835 - wet * 2.00667644, 1.0) - f0) + f0
    kd = sat(1 - f0)
    _aoc, sq = P["ao"]
    s_ms, d_ms = spec_ms(nol, novc, sq, k_r(r)), diff_ms(nol, sq)
    specular = np.repeat((facing * nol * vis * d * f * falloff * np.minimum(shadow, s_ms))[:, None], 3, -1)
    diffuse = P["diffuse_color"] * (falloff * nol * INV_PI * kd * np.minimum(shadow, d_ms))[:, None]
    return diffuse, specular, np.zeros_like(diffuse)


def eye(P, l, falloff, inv_dist, sr, shadow):
    r = np.maximum(0.0399999991, P["gb"][:, 2])
    nol_raw = np.sum(P["n"] * l, -1)
    nol = wrap_nol(nol_raw, sr, falloff)
    a = r * r
    a2 = a * a
    sin_alpha = sat(((1 - a) * sr) * inv_dist)
    iris_nol = wrap_nol(np.sum(P["ne"] * l, -1), sr, falloff)
    noh, vohc, novc = sphere_max_noh(nol_raw, np.sum(P["n"] * P["v"], -1), np.sum(P["v"] * l, -1), sin_alpha)
    e_norm = energy(a, a2, sin_alpha, vohc)
    wet = P["wet"]
    f0 = 0.0387251824 - wet * 0.0348016247
    sclera = P["gb"][:, 0]
    depth = sat(P["gc"][:, 3])
    dn = unit(P["gd"][:, :3] * 2 - 1)
    ne = P["ne"]
    lr = unit((l - ne) * 0.671140909 + ne)
    bt = unit(np.cross(ne, dn))
    x, y = np.sum(lr * dn, -1), np.sum(bt * lr, -1)
    p = np.maximum(0.00999999978, 1 - sat((depth * 2.70000005) * np.sqrt(y * y + x * x)))
    q = sat(p - np.sqrt((y * 0.779999971) ** 2 + (x * 0.779999971 + depth * 2.0) ** 2) * 0.550000012)
    caustic = np.maximum(1.0, 1 / p) * np.minimum((1 / p) * q, 1.0)
    iris_soft = sat(1 - (1 - iris_nol) ** 2)
    with np.errstate(divide="ignore", invalid="ignore"):
        el = sat(((novc * 0.0799999982 + 0.0266916007) / (novc + 0.466495007)) * np.exp2(novc * -45.5482025))
        e = np.maximum(9.99999997e-07, 1 - el)
        b = pow5(1 - novc) * np.power(np.power(novc, 0.381623983) * 2.36650991 + 0.0387331992, 0.0799999982)
    msc = ((1 / e) * (1 - e)) * 0.0387251824 + 1
    kd_e = sat(1 - msc * ((e - b) * 0.0387251824 + b))
    pk = np.floor(P["gd"][:, 3] * 255.0 + 0.5).astype(int)
    cx = (np.maximum(1, pk & 15) - 8.0) * 0.142857149
    cy = (np.maximum(1, (pk >> 4) & 15) - 8.0) * 0.142857149
    c = unit(np.stack([cx, cy, np.sqrt(np.maximum(0.0, 1 - (cx * cx + cy * cy)))], -1))
    nc = c[:, :1] * dn + c[:, 1:2] * bt + c[:, 2:3] * ne
    iris_wrap = np.maximum(0.0, (np.sum(nc * lr, -1) + 1) * 0.5) ** 3
    eye_aos = np.maximum(0.00100000005, np.sqrt(np.maximum(0.0, 1 - P["gb"][:, 1])))
    iris_ms = sat((1 / eye_aos) * iris_wrap) ** 2
    diff_nol = (iris_nol - iris_wrap) * sclera + iris_wrap
    iris_term = caustic * caustic * 1.20000005 * iris_soft * kd_e
    diff_scale = (1 - iris_term) * sclera + iris_term
    contact = P["contact"]
    diff_occ = (contact - iris_ms) * sclera + iris_ms
    d = (noh * noh) * (a2 - 1) + 1
    vis = 0.5 / (a * ((novc + nol) - (nol * 2) * novc) + (nol * 2) * novc)
    f = pow5(1 - vohc) * (np.minimum(1.93625915 - wet * 1.74008119, 1.0) - f0) + f0
    kd_s = sat(1 - f0)
    spec_s = a2 * INV_PI * nol * e_norm / (d * d) * vis * f
    _, sq = P["eye_ao"]
    s_ms, d_ms = spec_ms(nol, novc, sq, k_r(r)), diff_ms(diff_nol, sq)
    specular = np.repeat((spec_s * falloff * np.minimum(shadow, np.minimum(s_ms, contact)))[:, None], 3, -1)
    diffuse = (
        P["diffuse_color"]
        * (falloff * diff_scale * diff_nol * INV_PI * kd_s * np.minimum(shadow, np.minimum(d_ms, diff_occ)))[:, None]
    )
    return diffuse, specular, np.zeros_like(diffuse)


def hair(P, l, falloff, inv_dist, sr, shadow):
    r = np.maximum(0.0399999991, P["gb"][:, 2])
    n, v = P["n"], P["v"]
    nova = np.sum(n * v, -1)
    x = unit(n * nova[:, None] - v)
    xol = np.sum(x * l, -1)
    y = unit(l - x * xol[:, None])
    t = unit(P["gd"][:, :3] * 2 - 1)
    tol, vol, xov = np.sum(t * l, -1), np.sum(v * l, -1), np.sum(x * v, -1)
    noy, yol, yov = np.sum(n * y, -1), np.sum(y * l, -1), np.sum(y * v, -1)
    z = unit(np.cross(y, x))
    zov, zol = np.sum(z * v, -1), np.sum(z * l, -1)
    nol = wrap_nol(yol, sr, falloff)
    sin_a = sat((sr * 0.769600034) * inv_dist)
    cos_a = np.sqrt(np.maximum(0.0, 1 - sin_a * sin_a))
    rol = (yol * 2) * yov - vol
    on = sin_a > 0
    snap = on & (rol >= cos_a)
    modify = on & ~(rol >= cos_a)
    r_inv = 1 / np.sqrt(np.maximum(9.99999975e-06, 1 - rol * rol)) * sin_a
    yolc = np.where(modify, r_inv * (yov - rol * yol) + cos_a * yol, yol)
    volc = np.where(modify, r_inv * (((yov * yov) * 2 - 1) - rol * vol) + cos_a * vol, vol)
    inv_len_h = 1 / np.sqrt(np.maximum(9.99999975e-06, volc * 2 + 2))
    noh2, xoh2, zoh2 = inv_len_h * (yolc + yov), inv_len_h * (xov + xol), inv_len_h * (zol + zov)
    noh1, xoh1, zoh1 = np.where(snap, 1.0, noh2), np.where(snap, 0.0, xoh2), np.where(snap, 0.0, zoh2)
    voh1 = np.where(snap, np.abs(yov), np.minimum(inv_len_h * (volc + 1), 1.0))
    vohc = np.maximum(9.99999975e-06, voh1)
    novh = sat(np.maximum(9.99999975e-06, np.abs(yov)))
    self_shadow = np.power(np.maximum(0.0, 1 - sat(-tol) ** 2), 24.0)
    wet = P["wet"]
    f0 = 0.0465205647 - wet * 0.0401335284
    f = pow5(1 - vohc) * (np.minimum(2.32602835 - wet * 2.00667644, 1.0) - f0) + f0
    a = r * r
    ax, ay = a * 0.550000012, a * 1.45000005
    vis = 0.5 / (
        np.sqrt((xol * ax) ** 2 + (zol * ay) ** 2 + nol * nol) * novh
        + np.sqrt((zov * ay) ** 2 + (xov * ax) ** 2 + novh * novh) * nol
    )
    a2 = a * a
    s1 = (xoh1 * xoh1) * 2.63636374 + (noh1 * noh1) * (a2 * 0.797500014) + (zoh1 * zoh1) * 0.37931034
    sx = (xoh2 * xoh2) * 2.63636374 + (zoh2 * zoh2) * 0.37931034
    d2 = 0.0634630248 / (sx + (noh2 * noh2) * 0.199374974) ** 2
    d3 = 0.253852129 / (sx + (noh2 * noh2) * 0.797500014) ** 2
    e_norm = energy(a, a2, sin_a, vohc)
    kd = sat(1 - f0)
    tt = np.exp2((tol * tol) * -12.0)
    wn = sat((noy + 1) * 0.392699093)
    s2 = (1 - xol * xol) ** 2
    with np.errstate(divide="ignore"):
        phase = (
            s2
            * (
                (((volc * volc) + 1) * 0.00807102676) * np.power(np.maximum(0.0, volc * 1.79999995 + 1.80999994), -1.5)
                - 0.0795774683
            )
            + 0.0795774683
        )
    k = 1 / np.sqrt(np.maximum(0.0625, 1 - xol * xol))
    dc = P["diffuse_color"]
    c1 = np.power(dc, k[:, None])
    n1 = (dc @ LUM) / np.maximum(9.99999975e-05, c1 @ LUM)
    c2 = np.power(dc, (k * 0.5)[:, None])
    n2 = (dc @ LUM) / np.maximum(9.99999975e-05, c2 @ LUM)
    spec_r = a2 * 0.253852129 * nol * self_shadow * vis / (s1 * s1) * f * e_norm * wn
    wd3 = wn * d3
    lobe_t = self_shadow * nol * kd * (((wn * d2) - (wd3 - (tt * 0.5) * wd3)) * 0.150000006 + (wd3 - (tt * 0.5) * wd3))
    lobe_s = self_shadow * 0.425000012 * kd * tt * phase
    half_lambert = nol * 0.5 + 0.5
    _, sq = P["ao"]
    s_ms = sat((1 / np.maximum(0.001, (1 - sat(nova)) ** 4 * sq * k_r(r))) * half_lambert) ** 2
    d_ms = sat((1 / np.maximum(0.001, sq)) * half_lambert) ** 2
    specular = np.repeat((spec_r * falloff * np.minimum(shadow, s_ms))[:, None], 3, -1)
    diffuse = c1 * (lobe_t * falloff * n1 * np.minimum(shadow, d_ms))[:, None]
    omni = c2 * (lobe_s * falloff * n2 * np.minimum(shadow, d_ms * d_ms))[:, None]
    return diffuse, specular, omni


def cloth(P, l, falloff, inv_dist, sr, shadow):
    r = np.maximum(0.5, P["gb"][:, 2])
    a = r * r
    a2 = a * a
    nol_raw = np.sum(P["n"] * l, -1)
    nol = wrap_nol(nol_raw, sr, falloff)
    sin_alpha = sat(((1 - a) * sr) * inv_dist)
    noh, vohc, novc = sphere_max_noh(nol_raw, np.sum(P["n"] * P["v"], -1), np.sum(P["v"] * l, -1), sin_alpha)
    e_norm = energy(a, a2, sin_alpha, vohc)
    dg = (a2 * INV_PI) / ((noh * noh) * (a2 - 1) + 1) ** 2
    inv_a2 = 1 / a2
    ds = ((inv_a2 + 1) * INV_PI) * np.power(np.maximum(0.0078125, 1 - noh * noh), inv_a2)
    d = ((novc * 0.5) * (dg - ds) + ds) * e_norm
    vis = 0.25 / ((novc + nol) - novc * nol)
    wet = P["wet"]
    f0 = 0.0672153756 - wet * 0.0528934859
    f = pow5(1 - vohc) * (np.minimum(3.3607688 - wet * 2.6446743, 1.0) - f0) + f0
    kd = sat(1 - f0)
    dc = P["diffuse_color"]
    gd_r = P["gd"][:, 0]
    spec_c = (f * d * vis)[:, None] + dc * ((1 - gd_r) * kd * d)[:, None]
    _, sq = P["ao"]
    s_ms, d_ms = spec_ms(nol, novc, sq, k_r(P["gb"][:, 2])), diff_ms(nol, sq)
    specular = spec_c * (nol * falloff * np.minimum(shadow, s_ms))[:, None]
    diffuse = dc * (gd_r * falloff * nol * kd * INV_PI * np.minimum(shadow, d_ms))[:, None]
    return diffuse, specular, np.zeros_like(diffuse)


BRANCHES = {
    DEFAULT_LIT: default_lit,
    SUBSURFACE_PROFILE: default_lit,
    SKIN: skin,
    EYE: eye,
    HAIR: hair,
    CLOTH: cloth,
}  # every other shading model takes no light


def pixels(s, idx, no_ao):
    """The per-pixel inputs of idx (transcription 1.3): G-buffer, F0 (wet), diffuse colour, AO."""
    P = {
        k: s[k][idx]
        for k in ("n", "ne", "v", "ga", "gb", "gc", "gd", "ssao", "model", "wet", "world", "scene_depth", "xs", "ys")
    }
    P["thin_film"] = s["thin_film"]
    is_eye = P["model"] == EYE
    metallic = np.where(is_eye, 0.0, P["gb"][:, 0])
    gao = np.where(is_eye, 1.0, P["gc"][:, 3])
    t = sat(P["ga"][:, 3])
    dielectric = np.maximum(
        0.0, np.minimum(np.where(t < 0.666666687, t * 0.0599999987, t * 0.360000014 - 0.200000003), 0.159999996)
    )
    spec_color = metallic[:, None] * (P["gc"][:, :3] - dielectric[:, None]) + dielectric[:, None]
    wet_f0 = np.power(np.maximum(0.0, spec_color - 0.0199999996) * 1.02040815, 1.39999998)
    P["f0"] = (wet_f0 - spec_color) * P["wet"][:, None] + spec_color
    white = is_eye | (P["model"] == SUBSURFACE_PROFILE) | (P["model"] == SKIN)
    P["diffuse_color"] = (1 - metallic)[:, None] * np.where(white[:, None], 1.0, P["gc"][:, :3])
    ssao = np.ones_like(P["ssao"]) if no_ao else P["ssao"]
    P["ao"] = ao_terms(ssao, np.ones_like(gao) if no_ao else gao)
    P["eye_ao"] = ao_terms(ssao, ssao * ssao)  # the eye's: (SSAO, SSAO^2) for (SSAO, G-buffer AO)
    return P


def eye_contact_shadow(s, P, l):
    """The eye's 8-step march toward the light through the closest HZB (transcription 1.7): 1 lit, 0 shadowed."""
    out = np.ones(len(P["model"]))
    k = np.nonzero(P["model"] == EYE)[0]
    if len(k) == 0:
        return out
    m, vtc = s["world_to_clip"], s["view_to_clip"]
    p = P["world"][k] + s["pre"]
    lk = np.broadcast_to(l, (len(P["model"]), 3))[k]
    one = np.ones((len(k), 1))
    c0 = np.concatenate([p, one], -1) @ m
    c1 = np.concatenate([p + lk * 2.0, one], -1) @ m
    sd = P["scene_depth"][k]
    zd = (c0[:, 2] + sd * vtc[2, 2]) / (c0[:, 3] + sd * vtc[2, 3])
    s0, s1 = c0[:, :3] / c0[:, 3:4], c1[:, :3] / c1[:, 3:4]
    ds = s1 - s0
    tol = np.maximum(np.abs(ds[:, 2]), np.abs(zd - s0[:, 2]))
    ctx = s["hzb_context"][:2]
    uv0 = np.stack([s0[:, 0] * 0.5 + 0.5, 0.5 - s0[:, 1] * 0.5], -1) * ctx
    duv = np.stack([ds[:, 0] * 0.5, ds[:, 1] * -0.5], -1) * ctx
    noise = s["noise"][s["frame"] & 7, P["ys"][k] & 127, P["xs"][k] & 127, 2] / 255.0  # .x: red
    lit = np.ones(len(k), bool)
    for i in range(8):
        t = (((noise + 0.316227764) + i) * 0.111111112) ** 2
        uv = duv * t[:, None] + uv0
        tx = np.clip(np.floor(uv * 2048).astype(int), 0, 2047)
        diff = ((-s0[:, 2] - tol) - t * ds[:, 2]) + s["hzb"][tx[:, 1], tx[:, 0]]
        lit &= ~(np.abs(diff) < tol)
    out[k] = lit
    return out


def source_texture(lt, l, image):
    """165072's light texture: a lat-long image around the light, looked up by the light-to-pixel direction in the
    light's (Direction, Tangent) frame (mip 0; the game's Sample picks a mip by the screen's derivatives)."""
    pd = -l
    d, t = lt["dir"], lt["tangent"]
    b = np.cross(t, d)
    vx, vy, vz = pd @ d, -(pd @ t), -(pd @ b)
    u = np.mod(np.arctan2(vy, vx) * 0.159154937 + 1.0, 1.0)
    v = np.arcsin(np.clip(vz, -1, 1)) * INV_PI + 0.5
    return bilinear(image, u, v, wrap_u=True)


def shade(s, P, l, falloff, inv_dist, sr, shadow, lit):
    """Every branch over the pixels `lit` selects: (diffuse with omni, specular)."""
    n = len(P["model"])
    diffuse, specular = np.zeros((n, 3)), np.zeros((n, 3))
    P["contact"] = eye_contact_shadow(s, P, l) if s["contact"] else np.ones(n)
    l = np.broadcast_to(l, (n, 3))
    for model, branch in BRANCHES.items():
        k = np.nonzero((P["model"] == model) & lit)[0]
        if len(k) == 0:
            continue
        Pk = {key: (val[k] if isinstance(val, np.ndarray) and val.shape[:1] == (n,) else val) for key, val in P.items()}
        Pk["ao"], Pk["eye_ao"] = tuple(x[k] for x in P["ao"]), tuple(x[k] for x in P["eye_ao"])
        dl, sl, ol = branch(Pk, l[k], falloff[k], inv_dist[k], sr, shadow[k])
        diffuse[k], specular[k] = dl + ol, sl
    return diffuse, specular


def radial_light(s, lt, idx, no_ao, image=None):
    """A lamp's (diffuse, specular) rgb a pixel of idx, unshadowed (transcription 1.5, 1.15)."""
    P = pixels(s, idx, no_ao)
    to = lt["pos"] - P["world"]
    dist_sqr = np.sum(to * to, -1)
    l = np.where((dist_sqr > 9.99999975e-05)[:, None], to / np.sqrt(np.maximum(dist_sqr, 1e-30))[:, None], 0.0)
    sr = lt["src_r"]
    q = (lt["inv_r"] * lt["inv_r"]) * dist_sqr
    mask = sat(1 - q * q) ** 2 * (dist_sqr >= sr * sr)
    if lt["spot"][0] > -2:
        mask = mask * sat((np.sum(l * lt["dir"], -1) - lt["spot"][0]) * lt["spot"][1]) ** 2
    dist_c = np.maximum(9.99999975e-05, np.maximum(1.0, dist_sqr))
    diffuse, specular = shade(s, P, l, 1 / dist_c, 1 / np.sqrt(dist_c), sr, np.ones(len(mask)), mask > 0)
    lc = mask[:, None] * lt["color"]
    if image is not None:
        lc = lc * source_texture(lt, l, image)
    return diffuse * lc, specular * lc


def sun_light(s, lt, idx, no_ao, attenuation):
    """The sun's (diffuse, specular) rgb a pixel of idx, shadowed by its attenuation as the game (transcription 2)."""
    P = pixels(s, idx, no_ao)
    n = len(P["model"])
    dist_c = max(9.99999975e-05, max(1.0, float(lt["dir"] @ lt["dir"])))
    shadow = np.ones(n)
    if lt["bits"] & 0x20000:
        la = attenuation[idx]
        fade = sat(lt["fade"][0] * P["scene_depth"] + lt["fade"][1])
        shadow = (fade * fade) * (1 - la) + la
    # The falloff only in the horizon wrap and the sphere's size: no output takes it.
    diffuse, specular = shade(
        s, P, lt["dir"], np.full(n, 1 / dist_c), np.full(n, 1 / np.sqrt(dist_c)), lt["src_r"], shadow, shadow > 0
    )
    return diffuse * lt["color"], specular * lt["color"]


def read_exr(path):
    import OpenEXR

    with OpenEXR.File(path) as f:
        return np.asarray(f.channels()["RGBA"].pixels, np.float64)[..., :3]


def against_hlsl(what, planes, valid, diffuse, specular):
    """The HLSL's diffuse and specular planes against ours, pixel by pixel over the pixels ours lights above its 20th
    percentile: |HLSL / numpy - 1| at the 99th percentile pixel of their sum."""
    ours = (diffuse + specular) @ LUM
    lit = valid & (ours > 0)
    sel = lit & (ours > np.percentile(ours[lit], 20))
    worst = 0.0
    for name, a, b in (
        ("diffuse", planes[0], diffuse),
        ("specular", planes[1], specular),
        ("both", planes[0] + planes[1], diffuse + specular),
    ):
        h, o = a @ LUM, b @ LUM
        m = sel & (o > 1e-6 * ours.max())
        rel = np.abs(h[m] / o[m] - 1)
        p = np.percentile(rel, [50, 90, 99, 99.9])
        print(
            "  the HLSL against the numpy, %s, %s: %d px, |HLSL / numpy - 1| at 50/90/99/99.9%%: %s; over all %.6f"
            % (what, name, m.sum(), np.array2string(p, precision=6), h[m].sum() / o[m].sum())
        )
        if name == "both":
            worst = p[2]
    return worst


def hlsl_check(prefix, cap, tg, s, valid, diffuse, specular):
    """Check 3 (the HLSL against this, pixel by pixel: the lamps before the sun, and the sun unshadowed) and check 4's
    picture (module docstring, --hlsl)."""
    planes = np.fromfile(prefix + "_lamps.f32", np.float32).reshape(4, H, W, 3).astype(np.float64)
    worst = against_hlsl("the lamps", planes, valid, diffuse, specular)
    sun_file = prefix + "_sun.f32"
    if os.path.exists(sun_file):
        entries = json.load(open(os.path.join(CAP, cap["lights"], "lights.json"), encoding="utf-8"))
        idx = np.nonzero(valid)
        sun_d, sun_s = np.zeros((H, W, 3)), np.zeros((H, W, 3))
        sun_d[idx], sun_s[idx] = sun_light(
            s, light_of(next(e for e in entries if e["eid"] == cap["sun"])), idx, False, np.ones((H, W))
        )
        sun_planes = np.fromfile(sun_file, np.float32).reshape(2, H, W, 3).astype(np.float64)
        worst = max(worst, against_hlsl("the sun unshadowed", sun_planes, valid, sun_d, sun_s))
    print("  check 3 (the 99th percentile pixel within 0.1%%): %s" % ("passed" if worst <= 0.001 else "FAILED"))
    shadowed = prefix + "_shadowed.f32"
    if os.path.exists(shadowed) and "last" in cap:
        tile_picture(prefix, cap, tg, s, shadowed)
    return worst <= 0.001


def tile_picture(prefix, cap, tg, s, shadowed):
    """Check 4's picture (--hlsl): the shadowed lamps' light, the game's and ours through our rays, and their tiles."""
    from PIL import Image

    sp = np.fromfile(shadowed, np.float32).reshape(4, H, W, 3).astype(np.float64)
    game = (
        (
            half_rgba(os.path.join(tg, "target_%d_after.bin" % cap["last"]))
            - half_rgba(os.path.join(tg, "target_%d_after.bin" % cap["sun"]))
        )[..., :3]
        / s["pre_exposure"]
    ) @ LUM
    rays, free = sp[2] @ LUM, (sp[0] + sp[1]) @ LUM
    t = 64
    ty, tx = (H + t - 1) // t, (W + t - 1) // t

    def pad(x):
        return np.pad(x, ((0, ty * t - H), (0, tx * t - W))).reshape(ty, t, tx, t).sum((1, 3))

    tg_, to_, tf_ = pad(game), pad(rays), pad(free)
    floor = np.percentile(tf_[tf_ > 0], 20)
    shown = tf_ > floor
    ratio = np.where(shown & (to_ > 0), tg_ / np.maximum(to_, 1e-30), 16.0)
    grey = np.where(shown, np.clip(128 + 64 * np.log2(np.clip(ratio, 1 / 16, 16)), 0, 255), 0).astype(np.uint8)
    tiles = np.kron(grey, np.ones((t, t), np.uint8))[:H, :W]
    both = np.concatenate([game, rays])
    top = np.percentile(both[both > 0], 99.5)

    def shade(x):
        return (np.clip(np.log2(np.maximum(x, 1e-30) / top) / 10 + 1, 0, 1) * 255).astype(np.uint8)

    picture = np.concatenate([shade(game), shade(rays), tiles], 1)[::2, ::2]
    Image.fromarray(picture).save(prefix + "_tiles.png")
    r = ratio[shown]
    print(
        "  check 4's picture: %s_tiles.png; %d tiles, the game's over ours at 10/50/90%%: %s"
        % (prefix, shown.sum(), np.array2string(np.percentile(r, [10, 50, 90]), precision=4))
    )


def main():
    args = sys.argv[1:]
    opt = {}
    for flag in ("--what", "--png", "--save", "--hlsl"):
        if flag in args:
            k = args.index(flag)
            opt[flag[2:]] = args[k + 1]
            del args[k : k + 2]
    no_ao = "--no-ao" in args
    no_contact = "--no-contact" in args or "--hlsl" in opt
    args = [a for a in args if not a.startswith("--")]
    if args[0].endswith(".json"):
        with open(args[0], encoding="utf-8") as stream:
            cap = json.load(stream)
    else:
        cap = CAPTURES[args[0]]
    what = opt.get("what", "lamps")
    entries = json.load(open(os.path.join(CAP, cap["lights"], "lights.json"), encoding="utf-8"))
    tg = os.path.join(CAP, cap["targets"])
    eid = cap["first"] if what == "lamps" else cap["sun"]
    dump = Dump(os.path.join(CAP, cap["draws"], "eid_%d" % eid))
    # The sun's light scales (the fog contexts', the directional modifier): 1 in every capture here.
    scales = [row[0] for row in dump.array("View_FogContextLightContext")]
    scales.append(dump.view("View_LightModifierDirectionalLight")[0])
    if any(abs(x - 1) > 1e-6 for x in scales):
        raise SystemExit("a fog context's light scale or the directional modifier is not 1: not transcribed here")
    # Check 3 decodes G-buffer C as the GPU does (local_shadow_test measures it: the formula's within 0.5%).
    srgb = np.fromfile(opt["hlsl"] + "_srgb.f32", np.float32).astype(np.float64) if "hlsl" in opt else None
    s = load_surface(dump, srgb)
    s["contact"] = not no_contact
    valid = s["depth"] > 0
    diffuse, specular = np.zeros((H, W, 3)), np.zeros((H, W, 3))
    whole = np.ones((H, W), bool)
    if what == "lamps":
        game = (
            half_rgba(os.path.join(tg, "target_%d_before.bin" % cap["sun"]))
            - half_rgba(os.path.join(tg, "target_%d_before.bin" % cap["first"]))
        )[..., :3] / s["pre_exposure"]
        draws = [e for e in entries if cap["first"] <= e["eid"] < cap["sun"] and e["ps"].split()[-1] in cap["shaders"]]
        folder = os.path.join(CAP, cap["draws"], "source_textures")
        images = {}
        for e in draws:
            lt = light_of(e)
            if e.get("attenuation") not in (None, [1, 1]):
                raise SystemExit("lamp %d has a shadow texture: not before the sun" % lt["eid"])
            image = None
            if lt["shader"] == cap["textured"]:
                if "source_images" in cap:
                    path = cap["source_images"][str(lt["eid"])]
                else:
                    path = os.path.join(folder, next(f for f in os.listdir(folder) if f.endswith(".exr")))
                if path not in images:
                    images[path] = read_exr(path)
                image = images[path]
            to = lt["pos"] - s["world"]
            idx = np.nonzero(valid & (np.sum(to * to, -1) * lt["inv_r"] ** 2 < 1))
            if len(idx[0]) == 0:
                continue
            dl, sl = radial_light(s, lt, idx, no_ao, image)
            diffuse[idx] += dl
            specular[idx] += sl
    else:
        game = (
            half_rgba(os.path.join(tg, "target_%d_after.bin" % eid))
            - half_rgba(os.path.join(tg, "target_%d_before.bin" % eid))
        )[..., :3] / s["pre_exposure"]
        draws = [e for e in entries if e["eid"] == eid]
        la = bgra(dump.tex("LightAttenuationTexture"))
        attenuation = la[..., 0] * la[..., 2]  # .x .z
        idx = np.nonzero(valid)
        dl, sl = sun_light(s, light_of(draws[0]), idx, no_ao, attenuation)
        diffuse[idx] += dl
        specular[idx] += sl
        whole = attenuation >= 1
    ours = diffuse + specular
    g, o, sp = game @ LUM, ours @ LUM, specular @ LUM
    print(
        "capture %s, %s: %d draws (%s), pre-exposure %.6g%s%s"
        % (
            args[0],
            what,
            len(draws),
            ", ".join(sorted(set(e["ps"].split()[-1] for e in draws))),
            s["pre_exposure"],
            "; without the AO's micro-shadows" if no_ao else "",
            "; without the eye's contact shadow" if no_contact else "",
        )
    )
    sel = valid & whole
    if not np.any(sel & (o > 0)):
        print("  no pixel the light reaches whole (its attenuation is 1 nowhere)")
    else:
        floor = np.percentile(o[sel & (o > 0)], 20)
        for model in sorted(set(s["model"][sel & (o > floor)].tolist())):
            m = sel & (o > floor) & (s["model"] == model)
            if m.sum() < 50:
                continue
            r = g[m] / o[m]
            print(
                "  model %2d: %7d px, game/ours at 10/25/50/75/90%%: %s; over all %.4f; specular %.0f%% of ours"
                % (
                    model,
                    m.sum(),
                    np.round(np.percentile(r, [10, 25, 50, 75, 90]), 4),
                    g[m].sum() / o[m].sum(),
                    100 * sp[m].sum() / o[m].sum(),
                )
            )
    ok = hlsl_check(opt["hlsl"], cap, tg, s, valid, diffuse, specular) if "hlsl" in opt else True
    if "save" in opt:
        np.save(opt["save"], np.stack([game, diffuse, specular]).astype(np.float32))
        np.save(opt["save"] + ".model.npy", s["model"].astype(np.uint8))
    if "png" in opt:
        from PIL import Image

        m = sel & (o > 0)
        ratio = np.zeros((H, W))
        ratio[m] = np.log2(np.clip(g[m] / o[m], 1 / 16, 16))
        Image.fromarray(np.where(m, 128 + ratio * 64, 0).clip(0, 255).astype(np.uint8)).save(opt["png"])
    if "hlsl" in opt:  # the verdict last, as the offline tests give it (tools/run_tests.sh prints the last line)
        print("PASS" if ok else "FAIL")
        sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
