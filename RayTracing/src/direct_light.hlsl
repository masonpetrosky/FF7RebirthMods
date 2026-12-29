// Stage 7 item 3: in-game path-traced direct light (ReSTIR DI Form B for local lamps + soft-disc sun shadow ray),
// writing `(lamps + sun) * PreExposure` additively into the game's SceneColor UAV (`OutTextureColor`) right before
// the ambient/reflection composite (when Fit == 0).
//   - DirectLightPT (cs_6_5, 8x8): fused Form B (RIS 8 + 2x2 permuted temporal reuse with motion-vector & PrevView
//     reprojection, PrevSurface validation, LampRemap, M cap 20, GBH; zero spatial reuse -> 0 B alloca) + 1 soft
//     lamp shadow ray + 1 soft sun disc shadow ray. Skin, eyes and hair keep no history: each of their brightest
//     lamps has a ray of its own every frame (IsBody).
//   - What the history may not do (2026-12-24, docs/recon.md, "Bruises after a cut"): outlive a camera cut (kFlagCut);
//     hold back a lamp the last frame did not have, or had dimmer or elsewhere (DiTargetThen); or keep a place dark
//     that something moving has just let the light back into (the hidden point an entry carries).
//   - DirectLightFinish (cs_6_5, 1x1): stores PrevView (RememberView layout) and flips history parity in State.
//   - TEST_OUT=1: offline test form writing un-pre-exposed RGB float3 to TestOut (u2, 16 B/px) and luminance to
//     TestOut's second plane, skipping SceneColor UAV.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
Texture2D<float4> GBufferC : register(t7);       // base colour, sRGB view (linear when loaded); alpha = material AO
Texture2D<float4> GBufferD : register(t8);       // thin film, omni diffuse, eye data
Texture2D<float4> GBufferE : register(t9);       // eye iris normal
Texture2D<float> ScreenSpaceAO : register(t10);  // our RT-AO or game SSAO
Texture2D<float4> ThinFilmTable : register(t11); // View_ThinFilmTableTexture (32x32)
Texture2D<float2> Velocity : register(t12);      // GBufferVelocityTexture (SSR draw's)
ByteAddressBuffer LampsThen : register(t13);     // the last frame's LampsIn (kFlagThen)
ByteAddressBuffer LampsIn : register(t14);       // lamps::Lamp records (64 B each) + world grid
// prev_lamp_count words: each of the last frame's lamps' index now (~0u gone); then, with kFlagThen, lamp_count: each
// lamp's index then (~0u it was not there).
ByteAddressBuffer LampRemap : register(t15);

ByteAddressBuffer SkyLevelIn : register(t16);    // the sky's buffer: the level's shadow map in it (sun_map.hlsli)
RWByteAddressBuffer State : register(u0);        // [0..127]: PrevView; [128..]: 2 ping-pong history slots (20 B/px)
RWByteAddressBuffer Fit : register(u1);          // scene_fit.hlsl's verdict: word 0 == 0 when fits
RWByteAddressBuffer TestOut : register(u2);      // TEST_OUT=1: float4 RGB + luminance plane
#if !TEST_OUT
RWTexture2D<float4> SceneColor : register(u3);   // game's OutTextureColor UAV
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS_SUN];
};

#include "direct_light_shared.h"

cbuffer Constants : register(b0, space99) {
  FF7RT_DIRECT_LIGHT_CONSTANTS_FIELDS
};

static const uint kCasters = 0x01;  // InstanceMask bits (draws.hpp)

#include "alpha.hlsli"
#include "scene_rays.hlsli"
#define FF7RT_PIXEL_MARKS Fit
#include "surface_rays.hlsli"
#include "hair_light.hlsli"

float4 DirectBilinear(Texture2D<float4> t, uint2 size, float2 uv) {
  const float x = clamp(uv.x * size.x - 0.5, 0.0, size.x - 1.0);
  const float y = clamp(uv.y * size.y - 0.5, 0.0, size.y - 1.0);
  const float fx = x - floor(x), fy = y - floor(y);
  const int x0 = int(floor(x)), x1 = min(x0 + 1, int(size.x) - 1);
  const int y0 = int(floor(y)), y1 = min(y0 + 1, int(size.y) - 1);
  const float4 top = lerp(t.Load(int3(x0, y0, 0)), t.Load(int3(x1, y0, 0)), fx);
  return lerp(top, lerp(t.Load(int3(x0, y1, 0)), t.Load(int3(x1, y1, 0)), fx), fy);
}

float3 GameThinFilm(float2 uv) {
  uint w, h;
  ThinFilmTable.GetDimensions(w, h);
  return DirectBilinear(ThinFilmTable, uint2(w, h), uv).rgb;
}

#include "direct_light.hlsli"
#include "lamp_grid.hlsli"
#include "lamp_light.hlsli"
#include "sun_map.hlsli"
#include "sun_scale.hlsli"

float2 DirectOctEncode(float3 d) {
  float2 p = d.xy / (abs(d.x) + abs(d.y) + abs(d.z) + 1e-12);
  if (d.z < 0) p = (1.0 - abs(p.yx)) * float2(p.x >= 0 ? 1.0 : -1.0, p.y >= 0 ? 1.0 : -1.0);
  return p;
}

float3 DirectOctDecode(float2 e) {
  float3 v = float3(e, 1.0 - abs(e.x) - abs(e.y));
  if (v.z < 0) v.xy = (1.0 - abs(v.yx)) * float2(v.x >= 0 ? 1.0 : -1.0, v.y >= 0 ? 1.0 : -1.0);
  return normalize(v);
}

bool DirectSurfaceAt(uint2 pixel, out GameSurface s, out float3 surface) {
  s = (GameSurface)0;
  surface = 0;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;
  surface = SurfaceAt(int2(pixel), device_z);
  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  const int3 at3 = int3(pixel, 0);
  const float4 ga = GBufferA.Load(at3);
  const float4 gb = GBufferB.Load(at3);
  const uint model = uint(round(gb.a * 255)) & 15u;
  const float4 gc = GBufferC.Load(at3);
  const float4 gd = GBufferD.Load(at3);
  const float4 ge = model == kGameEye ? GBufferE.Load(at3) : float4(0.5, 0.5, 1.0, 0.0);
  const float ssao = (flags & kFlagNoSsao) != 0 ? 1.0 : ScreenSpaceAO.Load(at3);
  s = MakeGameSurface(ga, gb, gc, gd, ge, v, ssao, 0.0, 1.0);
  return true;
}

// Lightweight surface load for RIS/MIS target evaluation (skips GBufferE, ScreenSpaceAO, GameAoTerms pow5/sqrt,
// and wetness pow): ~2x cheaper than full DirectSurfaceAt while giving exact inputs to DiTarget and LampVisible.
bool DirectTargetSurfaceAt(uint2 pixel, out GameSurface s, out float3 surface) {
  s = (GameSurface)0;
  surface = 0;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;
  surface = SurfaceAt(int2(pixel), device_z);
  const int3 at3 = int3(pixel, 0);
  const float4 ga = GBufferA.Load(at3);
  const float4 gb = GBufferB.Load(at3);
  const uint model = uint(round(gb.a * 255)) & 15u;
  const float4 gc = GBufferC.Load(at3);
  const float4 gd = GBufferD.Load(at3);
  s.n = normalize(ga.xyz * 2 - 1);
  s.ne = s.n;
  s.v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  s.gb = gb;
  s.gc = gc;
  s.gd = gd;
  s.model = model;
  s.body = IsBody(model);
  const bool eye = model == kGameEye;
  const float metallic = eye ? 0.0 : gb.r;
  s.f0 = GameF0(ga.a, gb.r, model, gc.rgb);
  const bool white = eye || model == kGameSubsurfaceProfile || model == kGamePreintegratedSkin;
  s.diffuse_color = (1.0 - metallic) * (white ? float3(1, 1, 1) : gc.rgb);
  return true;
}

// Completes a DirectTargetSurfaceAt GameSurface with ScreenSpaceAO micro-shadows and Eye iris normal right before
// exact GameShade (DiRadianceSplit / GameSunRadiance), keeping AO/Eye loads and registers out of the RIS/MIS loops.
void FinishGameSurface(uint2 pixel, inout GameSurface s) {
  const int3 at3 = int3(pixel, 0);
  const bool eye = s.model == kGameEye;
  if (eye) s.ne = normalize(GBufferE.Load(at3).xyz * 2 - 1);
  const float ssao = (flags & kFlagNoSsao) != 0 ? 1.0 : ScreenSpaceAO.Load(at3);
  const float gao = eye ? 1.0 : s.gc.a;
  GameAoTerms(ssao, gao, s.aoc, s.sqrt_one_minus_ao);
  float eye_aoc;
  GameAoTerms(ssao, ssao * ssao, eye_aoc, s.eye_sqrt_one_minus_ao);
  s.contact = 1.0;
}

// The nearest depth of 2x2 pixels, as the game's ClosestHZBTexture keeps it: 16-bit floats, rounded down (the same on
// every block of a saved frame). `at`: from the view's corner, in blocks.
float ClosestDepth(float2 at) {
  const int2 block = clamp(int2(floor(at)), 0, int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy + 1.0) / 2 - 1);
  const int2 p = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + 2 * block;
  const float z = max(max(Depth.Load(int3(p, 0)), Depth.Load(int3(p + int2(1, 0), 0))),
                      max(Depth.Load(int3(p + int2(0, 1), 0)), Depth.Load(int3(p + int2(1, 1), 0))));
  return asfloat(asuint(z) & 0xFFFFE000u);
}

// The contact shadow the game gives an eye under every light, the broad fills too: 8 steps over the 2 cm toward it (1
// lit, 0 shadowed). What the picture shows before a step hides the light, up to half the way to the camera, so the
// lids, the lashes and a fringe take more off an eye than a ray finds in its way: without it Cloud's right eye had a
// second highlight beside the game's (2026-12-24, Chapter 12's cabin). The steps' dither is the game's blue noise there.
float EyeContactShadow(uint2 pixel, float3 surface, float3 l) {
  const float4 x = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP], y = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1],
               z = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2];
  const float4 here = surface.x * x + surface.y * y + surface.z * z + ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 3];
  const float4 there = here + 2.0 * (l.x * x + l.y * y + l.z * z);
  const float3 from = here.xyz / here.w, way = there.xyz / there.w - from;
  const float thickness = 2.0 * max(abs(way.z), 0.5 * from.z);
  const float2 rect = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy, blocks = float2(0.25, -0.25) * rect;
  const float2 at = from.xy * blocks + 0.25 * rect;
  const float dither = UnitPoint(NetPoint(pixel, frame, kNetContact, 0u, 0u)).x;
  [loop] for (uint i = 0u; i < 8u; ++i) {
    const float root = (float(i) + 0.316227764 + dither) / 9.0, t = root * root;
    const float before = ClosestDepth(at + t * way.xy * blocks) - (from.z + t * way.z);
    if (before > 0.0 && before < thickness) return 0.0;
  }
  return 1.0;
}

// Lightweight geometry-only load (Depth + GBufferA + GBufferB.a) for 2x2 permutation & temporal surface checks,
// avoiding loading GBufferC/D/E/AO or holding a full 128 B GameSurface live across RIS and ray traversal.
bool DirectGeomAt(uint2 pixel, out float3 surface, out float3 n, out uint model) {
  surface = 0;
  n = float3(0, 0, 1);
  model = 0u;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;
  surface = SurfaceAt(int2(pixel), device_z);
  const int3 at3 = int3(pixel, 0);
  n = normalize(GBufferA.Load(at3).xyz * 2 - 1);
  model = uint(round(GBufferB.Load(at3).a * 255)) & 15u;
  return true;
}

struct DiReservoir {
  uint lamp;
  uint seed;
  float W, M, w_sum;
};

DiReservoir EmptyDiReservoir() {
  DiReservoir r = (DiReservoir)0;
  r.lamp = ~0u;
  return r;
}

// A point of a lamp (its index and the point's seed) that something which moves hid from a pixel: ~0u none.
struct Hidden {
  uint lamp;
  uint seed;
};

Hidden NoneHidden() {
  Hidden h;
  h.lamp = ~0u;
  h.seed = 0u;
  return h;
}

// A pixel's entry, kHistoryEntryBytes: the reservoir's lamp and the hidden point's (16 bits each, 0xFFFF none); W;
// M in eighths (8 bits), the shading model (4), the reservoir's seed (12) and the hidden point's low 8 bits; the
// distance from the camera; the normal (14 bits an axis) and the hidden seed's high 4.
void LoadHistoryEntry(uint byte_off, out DiReservoir r, out Hidden hidden, out float prev_dist, out float3 prev_n,
                      out uint prev_model) {
  const uint4 a = State.Load4(byte_off);
  const uint b = State.Load(byte_off + 16);
  r.lamp = a.x & 0xFFFFu;
  hidden.lamp = a.x >> 16;
  if (r.lamp == 0xFFFFu) r.lamp = ~0u;
  if (hidden.lamp == 0xFFFFu) hidden.lamp = ~0u;
  r.W = asfloat(a.y);
  r.M = float(a.z & 0xFFu) * (1.0 / 8.0);
  r.w_sum = 0;
  prev_model = (a.z >> 8) & 15u;
  r.seed = (a.z >> 12) & 0xFFFu;
  hidden.seed = (a.z >> 24) | ((b >> 28) << 8);
  prev_dist = asfloat(a.w);
  prev_n = DirectOctDecode(float2(b & 0x3FFFu, (b >> 14) & 0x3FFFu) / 16383.0 * 2.0 - 1.0);
  if (!isfinite(r.W) || !(r.M > 0)) {
    r.lamp = ~0u;
    r.seed = 0u;
    r.W = 0;
    r.M = 0;
  }
}

void StoreHistoryEntry(uint byte_off, DiReservoir r, Hidden hidden, float dist, float3 n, uint model) {
  const uint m = min(uint(max(r.M, 0.0) * 8.0 + 0.5), 0xFFu);
  const uint2 q = uint2(saturate(DirectOctEncode(n) * 0.5 + 0.5) * 16383.0 + 0.5);
  State.Store4(byte_off,
               uint4((r.lamp & 0xFFFFu) | (hidden.lamp << 16), asuint(r.W),
                     m | ((model & 15u) << 8) | ((r.seed & 0xFFFu) << 12) | (hidden.seed << 24), asuint(dist)));
  State.Store(byte_off + 16, q.x | (q.y << 14) | (((hidden.seed >> 8) & 15u) << 28));
}

// What times the colour a lamp's record holds is the game's own this frame (lamp_marks.h): the record's may be coming
// in for the bounced light, or be there for that alone.
float DrawnShare(uint marks) {
  if ((marks & FF7RT_LAMP_NOT_DRAWN) != 0) return 0.0;
  const uint share = marks >> FF7RT_LAMP_SHARE_SHIFT;
  return share == 0 ? 1.0 : float(FF7RT_LAMP_SHARE_WHOLE) / float(share);
}

// A record as the game's own rows of a light. (What it may have beside the game's light is not the direct light's:
// lamp_light.hlsli.)
void LampToRows(uint i, out float4 rows[7]) {
  const uint at = i * 64;
  const float4 a = asfloat(LampsIn.Load4(at));
  const float4 b = asfloat(LampsIn.Load4(at + 16));
  const float4 c = asfloat(LampsIn.Load4(at + 32));
  const float4 d = asfloat(LampsIn.Load4(at + 48));
  rows[0] = float4(0, 0, 0, d.w);  // (lamps::Lamp's `extra`)
  rows[1] = float4(a.xyz, LampOwnReach(c, d.x, a.w));
  rows[2] = float4(b.xyz * DrawnShare(asuint(d.y)), 0);
  rows[3] = float4(c.xyz, 0);
  rows[4] = 0;
  rows[5] = float4(c.w, d.x, 0, 0);
  rows[6] = float4(b.w, 0, 0, 0);
}

void DiRadianceSplit(GameSurface s, float3 surface, float3 pre, uint lamp_idx, out float4 rows[7],
                     out float3 diffuse, out float3 specular) {
  LampToRows(lamp_idx, rows);
  float3 l;
  GameLampRadiance(s, surface, pre, rows, 1.0, diffuse, specular, l);
  const float3 pattern = AngularEmission(LampsIn.Load(lamp_idx * 64 + 56), l);
  diffuse *= pattern;
  specular *= pattern;
}

float DiTargetIn(ByteAddressBuffer lamps, GameSurface s, float3 surface, float3 pre, uint lamp_idx) {
  // Fast pure-ALU importance-sampling target p_hat (strictly positive wherever GameShade > 0, zero ThinFilmTable
  // fetches or per-model branches inside the 8-32-lamp RIS loop). Final shading still evaluates exact GameShade once
  // on the single winning lamp, keeping ReSTIR DI 100% mathematically unbiased while cutting RIS cost ~2x.
  const bool lit_model = s.model == kGameDefaultLit || s.model == kGameSubsurfaceProfile ||
                         s.model == kGamePreintegratedSkin || s.model == kGameEye || s.model == kGameHair ||
                         s.model == kGameCloth;
  if (!lit_model) return 0.0;
  const uint at = lamp_idx * 64;
  const float4 a = asfloat(lamps.Load4(at));
  const float3 to = TranslateLight(a.xyz, pre) - surface;
  const float dist_sqr = dot(to, to);
  const float q = (a.w * a.w) * dist_sqr;
  if (!(q < 1.0)) return 0.0;
  const float4 b = asfloat(lamps.Load4(at + 16));
  if (!(dist_sqr >= b.w * b.w)) return 0.0;
  const uint2 spot_and_marks = lamps.Load2(at + 48);
  const float l_lum = dot(b.xyz, kDirectLum) * DrawnShare(spot_and_marks.y);
  if (!(l_lum > 0.0)) return 0.0;
  const float3 l = dist_sqr > 9.99999975e-05 ? to * rsqrt(dist_sqr) : float3(0, 0, 0);
  const float dist_c = max(9.99999975e-05, max(1.0, dist_sqr));
  const float falloff = 1.0 / dist_c;
  const float nol_raw = dot(s.n, l);
  const bool wrap_model = s.model == kGamePreintegratedSkin || s.model == kGameEye || s.model == kGameHair;
  const float omni = (s.model == kGameDefaultLit || s.model == kGameSubsurfaceProfile) ? s.gd.b : 0.0;
  float nol = 0.0;
  if (wrap_model) {
    nol = max(0.05, nol_raw * 0.5 + 0.5);
  } else {
    nol = GameWrapNoL(nol_raw, b.w, falloff);
    if (!(nol > 0.0) && !(omni > 0.0)) return 0.0;
  }
  const float4 c = asfloat(lamps.Load4(at + 32));
  float mask = LampWindow(dist_sqr, LampOwnReach(c, asfloat(spot_and_marks.x), a.w));
  if (!(mask > 0.0)) return 0.0;
  if (c.w > -2.0) {
    const float spot_cos = dot(l, c.xyz) - c.w;
    if (!(spot_cos > 0.0)) return 0.0;
    const float spot = saturate(spot_cos * asfloat(spot_and_marks.x));
    mask *= spot * spot;
    if (!(mask > 0.0)) return 0.0;
  }
  const float r = max(0.04, GameRoughness(s.gb.b, s.model));
  const float a_r = r * r;
  const float a_eff = saturate(a_r + saturate(b.w * rsqrt(dist_c)));
  const float a2 = a_eff * a_eff;
  const float nov = max(1e-4, abs(dot(s.n, s.v)));
  const float3 h_raw = l + s.v;
  const float h_len2 = dot(h_raw, h_raw);
  const float noh = h_len2 > 1e-8 ? saturate(dot(s.n, h_raw * rsqrt(h_len2))) : 1.0;
  const float voh = h_len2 > 1e-8 ? saturate(dot(s.v, h_raw * rsqrt(h_len2))) : nov;
  const float d_den = noh * noh * (a2 - 1.0) + 1.0;
  const float d_ggx = (a2 * kDirectInvPi) / max(d_den * d_den, 1e-12);
  const float vis = 0.5 / max(a_eff * (nov + nol - 2.0 * nol * nov) + 2.0 * nol * nov, 1e-4);
  const float f0_l = dot(s.f0, kDirectLum);
  const float f90 = min(f0_l * 50.0, 1.0);
  const float fres = f0_l + (f90 - f0_l) * DirectPow5(1.0 - voh);
  const float diff_l = dot(s.diffuse_color, kDirectLum) * (nol * kDirectInvPi + omni * kDirectInvPi);
  const float spec_l = fres * d_ggx * vis * nol + (b.w > 0.0 ? 0.015 * f0_l : 0.0);
  const float brdf = max(diff_l + spec_l, 1e-4 * (nol + omni));
  return brdf * (mask * falloff * l_lum);
}

float DiTarget(GameSurface s, float3 surface, float3 pre, uint lamp_idx) {
  return DiTargetIn(LampsIn, s, surface, pre, lamp_idx);
}

// The target a lamp had for the last frame's samples: by its record of then, 0 where the game did not draw it. The
// history is weighed against this frame's sample by what each could have found: with today's target in its place, a
// lamp switched on, turned or moved this frame counted as one the last twenty samples had looked for in vain, and came
// in at a twentieth of its light a frame. `now` is the target today, the same for a steady lamp.
bool LampSteady(uint lamp_idx) {
  return (flags & kFlagThen) == 0 || (LampsIn.Load(lamp_idx * 64 + 52) & FF7RT_LAMP_STEADY) != 0;
}

float DiTargetThen(GameSurface s, float3 surface, float3 pre, uint lamp_idx, float now) {
  if (LampSteady(lamp_idx)) return now;
  const uint then = LampRemap.Load((prev_lamp_count + lamp_idx) * 4);
  return then < prev_lamp_count ? DiTargetIn(LampsThen, s, surface, pre, then) : 0.0;
}

// Skin, eyes, hair, fur and brows. The game blurs the light on skin and eyes before Ray Reconstruction sees it, which
// turns the noise and the lag of a reservoir into patches as wide as the blur: bruises, on a face. Strands are thinner
// than the history's pixels. Each of their brightest lamps has its own ray every frame instead, and nothing is kept
// (GameSurface's `body`).

// A point of a lamp's disc for a body's pixel, one of 2^log2_n: neighbours share the disc out evenly between them
// (NetPoint), so that the blur over them comes near the whole of it.
uint NetSeed(uint2 pixel, uint lamp_idx, uint i, uint log2_n) {
  const uint2 q = NetPoint(pixel, frame, kNetLamps + lamp_idx, i, log2_n);
  return (q.x >> 26) | ((q.y >> 26) << 6);
}

bool DiSameGeom(uint model_a, float3 n_a, float3 pos_a, float dist_a, uint model_b, float3 n_b, float3 pos_b,
                float dist_b) {
  if (model_a == kGameHair || model_b == kGameHair)
    return model_a == model_b && abs(dist_b - dist_a) < 0.05 * max(dist_a, 1.0);
  return dot(n_a, n_b) > 0.9 && abs(dot(pos_b - pos_a, n_a)) < 0.01 * max(dist_a, 1.0);
}

// Reprojects `world` (cm) into the previous frame's pixel coordinates (RememberView at State[0..127]).
bool LastViewPixel(float3 world, uint2 rect, out float2 f, out float expected) {
  const uint4 info = State.Load4(96);
  f = 0;
  expected = 0;
  if (info.y == 0 || info.z != (rect.x | (rect.y << 16))) return false;
  const float3 p = world + asfloat(State.Load3(64));
  const float4 c = p.x * asfloat(State.Load4(0)) + p.y * asfloat(State.Load4(16)) +
                   p.z * asfloat(State.Load4(32)) + asfloat(State.Load4(48));
  if (!(c.w > 0)) return false;
  const float2 ndc = c.xy / c.w;
  f = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * float2(rect) - 0.5;
  expected = length(p - asfloat(State.Load3(80)));
  return true;
}

// Decodes the game's GBufferVelocityTexture (SSR's exact formula, reflections.hlsl).
bool LastPixelByMotion(uint2 offset, uint2 rect, out float2 last_pixel) {
  last_pixel = 0;
  const float2 e = Velocity.Load(int3(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset, 0));
  if (e.x == 0) return false;
  const float2 motion = clamp((e - 32768.0 / 65535.0) * 4.00018310546875, -2.0, 2.0);
  const float4 jitter = ViewRows[FF7RT_ROW_TEMPORAL_AA_JITTER];
  const float2 uv = (float2(offset) + 0.5) / float2(rect);
  const float2 last = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) - motion - (jitter.xy - jitter.zw);
  last_pixel = float2(last.x * 0.5 + 0.5, 0.5 - last.y * 0.5) * float2(rect) - 0.5;
  return true;
}

bool PrevGeomAgrees(float3 n, uint model, float ref_dist, float prev_dist, float3 prev_n, uint prev_model,
                    bool by_motion) {
  if (!(prev_dist > 0)) return false;
  if (model == kGameHair || prev_model == kGameHair)
    return model == prev_model && abs(prev_dist - ref_dist) <= 0.05 * max(ref_dist, 1.0) + 2.0;
  const float tol = (by_motion ? 0.08 : 0.02) * max(ref_dist, 1.0) + (by_motion ? 8.0 : 2.0);
  const float n_min = by_motion ? 0.75 : 0.9;
  return abs(prev_dist - ref_dist) <= tol && dot(n, prev_n) >= n_min;
}

// Reprojects current-frame pixel offset `q_off` (with geometry `surf_q`, `n_q`, `model_q`, `dist_q`) into the
// previous frame's history buffer `State[read_base]` and validates geometry agreement.
bool LoadPrevHistory(uint2 q_off, uint2 rect_size, uint read_base, float3 surf_q, float3 n_q, uint model_q,
                     float dist_q, float3 pre, bool track_fast, inout bool fast_moving, out bool surf_ok,
                     out DiReservoir out_r, out Hidden hidden) {
  surf_ok = false;
  out_r = EmptyDiReservoir();
  hidden = NoneHidden();
  float2 last_px;
  float expected;
  if (!LastViewPixel(surf_q - pre, rect_size, last_px, expected)) return false;
  bool by_motion = false;
  if ((flags & kFlagVelocity) != 0) {
    float2 moved_px;
    if (LastPixelByMotion(q_off, rect_size, moved_px)) {
      if (track_fast && (length(moved_px - last_px) > 1.0 || length(float2(q_off) + 0.5 - moved_px) > 4.0))
        fast_moving = true;
      last_px = moved_px;
      by_motion = true;
    }
  }
  const int2 q_prev = int2(floor(last_px + 0.5));
  if (any(q_prev < 0) || any(q_prev >= int2(rect_size))) return false;
  DiReservoir cand;
  Hidden was_hidden;
  float prev_dist;
  float3 prev_n;
  uint prev_model;
  LoadHistoryEntry(read_base + (uint(q_prev.y) * width + uint(q_prev.x)) * kHistoryEntryBytes, cand, was_hidden,
                   prev_dist, prev_n, prev_model);
  if (!PrevGeomAgrees(n_q, model_q, by_motion ? dist_q : expected, prev_dist, prev_n, prev_model, by_motion))
    return false;
  surf_ok = true;
  if (!(cand.M > 0.0)) return false;
  if ((flags & kFlagRemap) != 0) {
    if (cand.lamp != ~0u) cand.lamp = cand.lamp < prev_lamp_count ? LampRemap.Load(cand.lamp * 4) : ~0u;
    if (was_hidden.lamp != ~0u)
      was_hidden.lamp = was_hidden.lamp < prev_lamp_count ? LampRemap.Load(was_hidden.lamp * 4) : ~0u;
  }
  // (A lamp gone since: its share of the samples stays counted, and what is left of them holds the other lamps'.)
  if (cand.lamp >= lamp_count) {
    cand.lamp = ~0u;
    cand.seed = 0u;
    cand.W = 0.0;
  }
  if (was_hidden.lamp < lamp_count) hidden = was_hidden;
  out_r = cand;
  return true;
}

// What a pixel sees of a point of a lamp: nothing, for the lamp's own reasons (its reach, its cone, the surface facing
// away); the point; or what stands before it, a thing of the scene that stays where it is or one that moves (a
// character, a prop: the instances from first_mover on).
static const uint kUnlit = 0u, kSeen = 1u, kHidden = 2u, kHiddenByMover = 3u;

// Soft lamp visibility (matching local_shadow.hlsl's LocalVisibilityOf).
// Deterministic for a given 12-bit disc_seed (64x64 equal-area disc sample) so ReSTIR DI visibility reuse satisfies
// V(X)^2 = V(X) across frames without soft-shadow penumbra darkening.
//
// The pixel whose lamp is asked, the one being lit or a neighbour: its rays start over its surface or over our copy of
// it (OverOurs).
static uint2 g_pixel;
// The point across the disc's middle from a seed's: half a turn of the angle, its bits 6-11.
static const uint kOppositeSeed = 1u << 11;

// The ray from a surface to that point: kUnlit or kSeen where none is needed, kHidden where `ray` is to be traced
// against the instances of `blocks`. `light_pos` the lamp's middle, `target` the point.
uint LampRay(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed, out RayDesc ray,
             out uint blocks, out float3 light_pos, out float3 target) {
  ray = (RayDesc)0;
  blocks = kCasters;
  light_pos = TranslateLight(rows[1].xyz, pre);
  target = light_pos;
  const float inv_radius = rows[1].w;
  if (!(inv_radius > 0)) return kUnlit;
  const float3 to_light = light_pos - surface;
  const float d2 = dot(to_light, to_light);
  if (!(d2 * inv_radius * inv_radius < 1.0) || !(d2 > 1e-4)) return kUnlit;
  const float d = sqrt(d2);
  const float3 l_dir = to_light / d;
  const float source_radius = max(0.0, rows[6].x);
  if (d <= source_radius) return kSeen;
  const float spot_cos = rows[5].x;
  if (spot_cos > -2.0) {
    const float3 axis_raw = rows[3].xyz;
    const float axis_len2 = dot(axis_raw, axis_raw);
    if (axis_len2 > 1e-6 && dot(l_dir, axis_raw * rsqrt(axis_len2)) <= spot_cos) return kUnlit;
  }
  float3 origin;
  if (s.model == kGameHair) {
    if (BehindHead(s.gd.rgb, l_dir)) return kUnlit;
    origin = HairRayOrigin(surface, l_dir, normal_scale * cam_dist, hair);
  } else {
    const float facing = dot(s.n, l_dir);
    const float sin_a = saturate(source_radius / max(d, 1.0));
    if (facing <= -sin_a && !LitFromBehind(s.model)) return kUnlit;
    const float side = s.model == 6u && facing < 0 ? -1.0 : 1.0;
    origin = LampShadowOrigin(OverOurs(int2(g_pixel), surface, s.n), s.n, side, l_dir, cam_dist, normal_bias,
                              normal_scale, light_bias);
  }
  const float stop = LampStop(source_radius, rows[0].w, lamp_clearance);
  if ((flags & kFlagSoftLamp) != 0 && source_radius > 0) {
    const float u = (float(disc_seed & 63u) + 0.5) * (1.0 / 64.0);
    const float v = (float((disc_seed >> 6) & 63u) + 0.5) * (1.0 / 64.0);
    const float eff_r = min(source_radius, max(0.0, d - stop) * 0.5);
    if (eff_r > 0) {
      const float3 t = normalize(abs(l_dir.z) < 0.999 ? cross(l_dir, float3(0, 0, 1)) : cross(l_dir, float3(1, 0, 0)));
      const float3 b = cross(l_dir, t);
      const float r = sqrt(u) * eff_r, a = 6.2831853 * v;
      target += r * (cos(a) * t + sin(a) * b);
    }
  }
  const float3 to_target = target - origin;
  const float target_d = length(to_target);
  const float tmax = target_d - stop;
  if (!(tmax > 0)) return kSeen;
  ray.Origin = origin;
  ray.Direction = to_target / target_d;
  ray.TMin = 0;
  ray.TMax = tmax;
  return kHidden;
}

// Whether that point is seen. `share`: what a point seen brings of its light, 1 or what the hair in the way lets past
// (hair_light.hlsli).
uint LampVisibility(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed,
                    bool skip_trace, out float share) {
  share = 1.0;
  RayDesc ray;
  uint blocks;
  float3 light_pos, target;
  const uint asks = LampRay(rows, surface, cam_dist, s, pre, disc_seed, ray, blocks, light_pos, target);
  if (asks != kHidden) return asks;
  if (skip_trace) return kSeen;
  if (s.body) {  // (no history: what hides the lamp is never asked)
    share = LightThroughHair(ray, blocks, HairLets(hair));
    return share > 0.0 ? kSeen : kHidden;
  }
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, blocks);
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return ThroughCrack(ray, blocks) ? kHidden : kSeen;
  return query.CommittedInstanceIndex() >= first_mover ? kHiddenByMover : kHidden;
}

// The same, seen or not: a reservoir holds a lamp whole or not at all.
uint LampVisibility(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed,
                    bool skip_trace) {
  float share;
  const uint seen = LampVisibility(rows, surface, cam_dist, s, pre, disc_seed, skip_trace, share);
  return seen == kSeen && share < 0.5 ? kHidden : seen;
}

bool LampVisible(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed,
                 bool skip_trace = false) {
  return LampVisibility(rows, surface, cam_dist, s, pre, disc_seed, skip_trace) == kSeen;
}

// Whether a point of a lamp found hidden may be back in view the next frame: what hides it moves, or the surface does
// (`moves`), or the lamp. Only such a point is worth a pixel's memory (Hidden) and a ray a frame.
bool MayOpen(uint seen, uint lamp_idx, bool moves) {
  return seen == kHiddenByMover || (seen == kHidden && (moves || !LampSteady(lamp_idx)));
}

// Soft sun disc visibility (matching sun_shadow.hlsl's SunVisibility + ToSunDisc).
// Uses 1 ray on static pixels and 4 stratified sun-disc rays on fast-moving/disoccluded pixels (e.g. characters
// running through dappled foliage/pergola shadows where DLSS-RR has weak temporal history). A body's pixel shares its
// 2 or 4 out with its neighbours' (NetPoint).
float SunVisibility(uint2 pixel, float3 surface, float cam_dist, GameSurface s, uint sun_rays,
                    bool skip_trace = false) {
  const float3 to_sun_raw = sun_rows[3].xyz;
  const float sun_len2 = dot(to_sun_raw, to_sun_raw);
  if (!(sun_len2 > 1e-6)) return 0.0;
  const float3 to_sun = to_sun_raw * rsqrt(sun_len2);
  float3 origin;
  if (s.model == kGameHair) {
    if (BehindHead(s.gd.rgb, to_sun)) return 0.0;
    origin = HairRayOrigin(surface, to_sun, normal_scale * cam_dist, hair);
  } else {
    const float facing = dot(s.n, to_sun);
    if (facing <= 0 && !LitFromBehind(s.model)) return 0.0;
    const float side = s.model == 6u && facing < 0 ? -1.0 : 1.0;
    const float3 over = OverOurs(int2(pixel), surface, s.n);
    origin = s.body ? LampShadowOrigin(over, s.n, side, to_sun, cam_dist, normal_bias, normal_scale, light_bias)
                    : over + s.n * (side * (normal_bias + normal_scale * cam_dist)) + to_sun * light_bias;
  }
  if (skip_trace) return 1.0;
  // What the rest of the level lets come there, which our scene may not have seen.
  float level = 1.0;
  if ((flags & kFlagLevelMap) != 0) {
    const bool behind = s.model == 6u && dot(s.n, to_sun) < 0;
    level -= LevelShade(surface, s.model == kGameHair ? to_sun : behind ? -s.n : s.n, to_sun);
    if (!(level > 0)) return 0.0;
  }
  const float sin_r = saturate(sun_rows[6].x);
  const bool soft = (flags & kFlagSoftSun) != 0 && sin_r > 0;
  const uint n = soft ? max(sun_rays, 1u) : 1u;
  float tan_r = 0;
  float3 t = 0, b = 0;
  if (soft) {
    tan_r = sin_r / sqrt(max(1.0 - sin_r * sin_r, 1e-6));
    t = normalize(abs(to_sun.z) < 0.999 ? cross(to_sun, float3(0, 0, 1)) : cross(to_sun, float3(1, 0, 0)));
    b = cross(to_sun, t);
  }
  float vis = 0;
  [loop] for (uint k = 0; k < n; ++k) {
    float3 dir = to_sun;
    if (soft) {
      const uint h =
          Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x5E7Du + k * 0x9E37u))));
      const float u = float(h >> 8) * (1.0 / 16777216.0);
      const float v = float(Hash(h) >> 8) * (1.0 / 16777216.0);
      float r = sqrt(n > 1u ? (float(k) + u) / float(n) : u) * tan_r;
      float a = (n > 1u ? (float(k) + v) * (6.2831853 / float(n)) : 6.2831853 * v);
      if (n > 1u && s.body) {
        const float2 q = UnitPoint(NetPoint(pixel, frame, kNetSun, k, firstbithigh(n)));
        r = sqrt(q.x) * tan_r;
        a = 6.2831853 * q.y;
      }
      dir = normalize(to_sun + r * (cos(a) * t + sin(a) * b));
    }
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0;
    ray.TMax = 1e7;
    if (s.body) {
      vis += LightThroughHair(ray, kCasters, HairLets(hair));
      continue;
    }
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, ray, kCasters);
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(ray, kCasters)) vis += 1.0;
  }
  return level * vis / float(n);
}

// Where a place has few lamps (kFewLamps), each that counts is asked by a ray of its own, as a body's pixel asks its own. That
// costs no more than choosing one of them and asking about it, the frame before's and a neighbour's, with the rays that
// find out what those could see and what has opened since; and it is sure of every lamp in every frame
// (docs/recon.md, "Few lamps: a ray each").
#if DIRECT_GUIDED
#include "direct_guide.hlsli"
#endif
static const float kWeakLamp = 0.05;  // less than this share of the place's light: drawn by lot among the weak

[numthreads(8, 8, 1)] void DirectLightPT(uint3 id : SV_DispatchThreadID) {
  const uint fit_cur = Fit.Load(0);
  const uint fit_prev = (flags & kFlagCheckPrevFit) != 0 ? Fit.Load(kFitPrevVerdictWord * 4u) : fit_cur;
  if (fit_prev != 0) return;
  // Transition frame (fit_prev == 0, fit_cur != 0), only where the judgement came after the lights (kFlagCheckPrevFit;
  // JudgeForLights): AtLightingDraw already skipped the game's lights using the
  // previous verdict while our scene no longer fits this view (e.g. Pause Menu / cutscene cut). Evaluate unshadowed
  // direct light for this single frame without tracing the mismatched TLAS or polluting ReSTIR history.
  const bool unshadowed_fallback = fit_cur != 0;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint parity = State.Load(96) & 1u;
  const uint read_base = 128u + parity * history_stride_bytes;
  const uint write_base = 128u + (parity ^ 1u) * history_stride_bytes;
  const uint at = id.y * width + id.x;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  g_pixel = pixel;

  GameSurface s;
  float3 surface;
  if (!DirectTargetSurfaceAt(pixel, s, surface)) {
#if DIRECT_GUIDED
    StoreSeen(at);
#else
    StoreHistoryEntry(write_base + at * kHistoryEntryBytes, EmptyDiReservoir(), NoneHidden(), 0.0, float3(0, 0, 1),
                      0u);
#endif
#if TEST_OUT
    if (test_accumulate == 0) TestOut.Store4(at * 16, 0u);
#endif
    return;
  }

  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float dist_p = length(surface - eye);
  float3 total_light = 0;
  float3 total_diffuse = 0;
  const uint test_bits = (flags >> kTestBitsShift) & 0xFFu;  // tests (the add-on's g_pt_debug), 0 in play

  // --- Local lamps via ReSTIR DI (bijective frame-shifted 2x2 permutation + exact Pairwise MIS); a body's each by a ray
  // of its own ---
  const bool body = BodyPixel(int2(pixel), s.model);
  s.body = body;
  DiReservoir mine = EmptyDiReservoir();
  Hidden hidden = NoneHidden();
  bool fast_moving = false;
  if (lamp_count > 0 && (flags & kFlagSunOnly) == 0) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x4D11u)));

    // Look up two previous-frame history neighbors for exact Pairwise MIS spatiotemporal reuse:
    //   r0: bijective frame-shifted 2x2 neighbor (1 px -> stays tight on shadow edges while breaking correlation),
    //   r1: random spatial neighbor in annulus [3, 12] px (propagates visible lamps across occluded dark shelves).
    // A first frame (kFlagFresh: ours did not run the frame before; kFlagCut: a camera cut) has no history to read:
    // every pixel of it is one newly in view, as a pixel whose history does not agree is. (A cut's went on being read
    // until 2026-12-24: a wall or a seat that both shots showed kept twenty frames' worth of samples of lamps that
    // were gone, and the new shot's own came in over half a second.)
    LampLists cell;
    const bool has_lamps = LampCell(surface - pre, cell) && cell.own > 0;
    const uint count = cell.own;
#if DIRECT_GUIDED
    // By the tile's list (direct_guide.hlsli). (A cell with more lamps than a pixel goes through draws one, unguided.)
    const bool few = !body && has_lamps && count <= 256u;
    const uint slots = body || count <= kFewLamps ? 4u : GUIDE_SLOTS;
    Guide guide = (Guide)0;
    if (has_lamps && count <= 256u && count > slots) guide = LoadGuide(surface - pre, rect_size, parity);
#else
    const bool few = !body && has_lamps && count <= kFewLamps;
#endif
    const bool chosen = !body && !few;  // its lamp is chosen among many, with those of the frame before
    const bool moves = (flags & kFlagVelocity) != 0 && Velocity.Load(int3(pixel, 0)).x != 0.0;
#if DIRECT_GUIDED
    const bool keeps_history = false;
#else
    const bool keeps_history = !unshadowed_fallback && (flags & kFlagTemporal) != 0 && di_m_cap > 0;
#endif
    const bool try_temporal = keeps_history && (flags & (kFlagFresh | kFlagCut)) == 0;
    bool got0 = false;
    bool got1 = false;
    bool same_surface = false;
    bool moved0 = false;
    DiReservoir r0 = EmptyDiReservoir();
    DiReservoir r1 = EmptyDiReservoir();
    Hidden hidden0 = NoneHidden();
    Hidden hidden1 = NoneHidden();
    uint2 q0_pixel = pixel;
    uint2 q1_pixel = pixel;
    if (try_temporal) {
      uint2 p0_off = id.xy;
      float3 surf_q0 = surface;
      float3 n_q0 = s.n;
      uint model_q0 = s.model;
      float dist_q0 = dist_p;
      float3 surf_q1 = surface;
      float3 n_q1 = s.n;
      uint model_q1 = s.model;
      float dist_q1 = dist_p;
      if (chosen && (flags & kFlagNoPermute) == 0) {
        const int2 shift = int2(frame & 1u, (frame >> 1) & 1u);
        const int2 shifted = int2(id.xy) + shift;
        const uint blk_h =
            Hash(frame * 0x2C1B3C6Du ^ (uint(shifted.x >> 1) * 0x9E3779B1u) ^ (uint(shifted.y >> 1) * 0x85EBCA77u) ^ 0x51u);
        const uint perm = 1u + (blk_h % 3u);
        const int2 cand_off = (shifted ^ int2(perm & 1u, perm >> 1)) - shift;
        if (any(cand_off != int2(id.xy)) && all(cand_off >= 0) && all(cand_off < int2(rect_size))) {
          const uint2 qp0 = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(cand_off);
          float3 sq0_pos, sq0_n;
          uint sq0_model;
          if (DirectGeomAt(qp0, sq0_pos, sq0_n, sq0_model)) {
            const float dq0 = length(sq0_pos - eye);
            if (DiSameGeom(s.model, s.n, surface, dist_p, sq0_model, sq0_n, sq0_pos, dq0)) {
              p0_off = uint2(cand_off);
              q0_pixel = qp0;
              surf_q0 = sq0_pos;
              n_q0 = sq0_n;
              model_q0 = sq0_model;
              dist_q0 = dq0;
              moved0 = true;
            }
          }
        }
      }
      got0 = LoadPrevHistory(p0_off, rect_size, read_base, surf_q0, n_q0, model_q0, dist_q0, pre, true, fast_moving,
                             same_surface, r0, hidden0);
      if (!got0 && moved0) {
        moved0 = false;
        q0_pixel = pixel;
        bool s0_ok = false;
        got0 = LoadPrevHistory(id.xy, rect_size, read_base, surface, s.n, s.model, dist_p, pre, true, fast_moving,
                               s0_ok, r0, hidden0);
        same_surface = same_surface || s0_ok;
      }

      // Warp-coherent alternating 8x8 tiles run a 2nd spatial neighbor (r1) via a frame-shifted coherent 8x8
      // permutation (<=7 px inside the same L1 cache tile, bridging block boundaries every frame for fast diffusion
      // across dark shelves/cubbies while keeping warp execution 100% uniform and 528-lamp crowd < 1.0 ms).
      if (chosen && (flags & kFlagNoPermute) == 0 && ((((id.x >> 3) ^ (id.y >> 3) ^ frame) & 1u) == 0u)) {
        const int2 shift8 = int2((frame * 5u) & 7u, (frame * 3u) & 7u);
        const int2 shifted8 = int2(id.xy) + shift8;
        const uint blk8 =
            Hash(frame * 0x85EBCA77u ^ (uint(shifted8.x >> 3) * 0x2C1B3C6Du) ^ (uint(shifted8.y >> 3) * 0x9E3779B1u) ^ 0xA3u);
        const uint perm8 = 1u + (blk8 % 63u);
        const int2 q1_off = (shifted8 ^ int2(perm8 & 7u, perm8 >> 3)) - shift8;
        if (any(q1_off != int2(id.xy)) && all(q1_off >= 0) && all(q1_off < int2(rect_size))) {
          const uint2 qp1 = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(q1_off);
          if (any(qp1 != q0_pixel)) {
            if (DirectGeomAt(qp1, surf_q1, n_q1, model_q1)) {
              dist_q1 = length(surf_q1 - eye);
              if (DiSameGeom(s.model, s.n, surface, dist_p, model_q1, n_q1, surf_q1, dist_q1)) {
                bool s1_ok = false;
                got1 = LoadPrevHistory(uint2(q1_off), rect_size, read_base, surf_q1, n_q1, model_q1, dist_q1, pre, false,
                                       fast_moving, s1_ok, r1, hidden1);
                if (got1) q1_pixel = qp1;
              }
            }
          }
        }
      }

      // The point of a lamp that something moving hid the frame before, looked at again: open now, the light is back,
      // and a history that could not find it would let it in a twentieth a frame. It is dropped, and the pixel taken
      // as one newly in view. (Asking every pixel whose samples were all in the dark instead would brighten the edges
      // of the shadows that stand still: there, dark samples and lit ones both belong.) In turn:
      //   0  r0's point from here: still hidden, it stays this pixel's memory;
      //   1  open, r0's again from the pixel r0 comes from, where it was hidden: the two may lie either side of a
      //      shadow's edge. Still hidden there, r0's dark is that pixel's own: this one's entry takes its place, for
      //      with r0 it would take over a dark it could never find out to be over (a shadow's trail: 7% of the light
      //      missing behind one that went 13 cm a frame, tests/direct_history.hpp);
      //   2  that entry's own point, from here;
      //   3  r1's from its own pixel, and
      //   4  from here: r1 is left out where either is open.
      bool opened = false;
      bool own = false;
      uint from_here = kUnlit;
      [loop] for (uint ask = 0u; ask < 5u && chosen; ++ask) {
        const bool of1 = ask >= 3u;
        if (opened || !(of1 ? got1 : got0)) continue;
        if (ask == 1u && (from_here != kSeen || !moved0)) continue;
        if (ask == 2u && !own) continue;
        const uint h_lamp = of1 ? hidden1.lamp : hidden0.lamp;
        const uint h_seed = of1 ? hidden1.seed : hidden0.seed;
        if (h_lamp == ~0u) continue;
        float4 rows[7];
        LampToRows(h_lamp, rows);
        if (!any(rows[2].xyz > 0)) continue;  // (the game does not draw it now)
        const bool away = (ask & 1u) != 0u;
        GameSurface at_h = (GameSurface)0;
        at_h.model = away ? (of1 ? model_q1 : model_q0) : s.model;
        at_h.body = IsBody(at_h.model);
        at_h.n = away ? (of1 ? n_q1 : n_q0) : s.n;
        const float3 surf_h = away ? (of1 ? surf_q1 : surf_q0) : surface;
        const float dist_h = away ? (of1 ? dist_q1 : dist_q0) : dist_p;
        g_pixel = !away ? pixel : of1 ? q1_pixel : q0_pixel;
        const uint seen = LampVisibility(rows, surf_h, dist_h, at_h, pre, h_seed, false);
        g_pixel = pixel;
        if (of1) {
          if (seen == kSeen) {
            got1 = false;
          } else if (!away && seen >= kHidden && hidden.lamp == ~0u) {
            hidden = hidden1;
          }
        } else if (away) {
          if (seen == kSeen) {
            opened = true;
          } else {
            own = true;
            moved0 = false;
            q0_pixel = pixel;
            bool own_ok = false;
            got0 = LoadPrevHistory(id.xy, rect_size, read_base, surface, s.n, s.model, dist_p, pre, true, fast_moving,
                                   own_ok, r0, hidden0);
            same_surface = same_surface || own_ok;
          }
        } else {
          from_here = seen;
          if (seen >= kHidden) hidden = hidden0;
          else if (seen == kSeen && !moved0) opened = true;
        }
      }
      if (opened) {
        got0 = false;
        got1 = false;
        same_surface = false;
      }
    }

    const bool disoccluded = keeps_history && !same_surface;
    if (disoccluded) fast_moving = true;
    const bool glossy_or_metal = (s.model != kGameEye && s.gb.r > 0.25) || GameRoughness(s.gb.b, s.model) < 0.45;
    // Each of the strongest lamps by a ray of its own: a body's, one's with few of them, and a glossy surface's that
    // moves or is newly in view.
    const bool exact = has_lamps && count <= 256u &&
                       (body || few || ((moves || disoccluded) && glossy_or_metal && (flags & kFlagNoGlossyRis) == 0));
    if (exact) {
      FinishGameSurface(pixel, s);
      uint top0 = ~0u, top1 = ~0u, top2 = ~0u, top3 = ~0u;
      float t0 = 0.0, t1 = 0.0, t2 = 0.0, t3 = 0.0;
      DiReservoir tail = EmptyDiReservoir();
      float tail_target = 0.0;
#if DIRECT_GUIDED
      DiReservoir others = EmptyDiReservoir();  // those not on the list
      float others_target = 0.0;
#endif
#if DIRECT_GUIDED
      // Where the cell has many, the listed ones and GUIDE_TRIES of all by lot, each for its part of the cell; a lamp of
      // the list that does not reach here has no target. (A body's pixel goes through them all: the game blurs its light into
      // patches.)
      const bool by_lot = !body && guide.known && count > GUIDE_WALK;
      const uint walk = by_lot ? kGuideEntries + GUIDE_TRIES : count;
      const float part = by_lot ? float(count) / GUIDE_TRIES : 1.0;
#else
      const uint walk = count;
#endif
      [loop] for (uint k = 0; k < walk; ++k) {
#if DIRECT_GUIDED
        uint lamp_i;
        if (!by_lot) {
          lamp_i = LampOfCell(cell, k);
        } else if (k < kGuideEntries) {
          lamp_i = ListedLamp(guide, k);
          if (lamp_i == ~0u) continue;
        } else {
          lamp_i = LampOfCell(cell, min(uint((k - kGuideEntries + Random(state)) * part), count - 1u));
          if (Listed(guide, lamp_i, false)) continue;
        }
#else
        const uint lamp_i = LampOfCell(cell, k);
#endif
        float target = DiTarget(s, surface, pre, lamp_i);
        if (!(target > 0.0)) continue;
        // (What an eye's cornea and this skin mirror is far from the target's one lobe: a lamp found by lot would come out
        // tens of times too bright, in one frame of many.)
        if (s.model == kGameEye || s.model == kGamePreintegratedSkin) {
          float4 its_rows[7];
          float3 d_l, s_l;
          DiRadianceSplit(s, surface, pre, lamp_i, its_rows, d_l, s_l);
          target = max(dot(d_l + s_l, kDirectLum), 0.01 * target);
        }
#if DIRECT_GUIDED
        if (by_lot ? k >= kGuideEntries : guide.known && !Listed(guide, lamp_i, true)) {
          others.w_sum += target * part;
          if (Random(state) * others.w_sum < target * part) {
            others.lamp = lamp_i;
            others_target = target;
          }
          continue;
        }
#endif
        uint ev_lamp = lamp_i;
        float ev_t = target;
        if (ev_t > t0) {
          uint tmp_l = top0; float tmp_t = t0;
          top0 = ev_lamp; t0 = ev_t;
          ev_lamp = tmp_l; ev_t = tmp_t;
        }
        if (ev_t > t1) {
          uint tmp_l = top1; float tmp_t = t1;
          top1 = ev_lamp; t1 = ev_t;
          ev_lamp = tmp_l; ev_t = tmp_t;
        }
#if DIRECT_GUIDED
        if (slots > 2u)
#endif
        if (ev_t > t2) {
          uint tmp_l = top2; float tmp_t = t2;
          top2 = ev_lamp; t2 = ev_t;
          ev_lamp = tmp_l; ev_t = tmp_t;
        }
#if DIRECT_GUIDED
        if (slots > 2u)
#endif
        if (ev_t > t3) {
          uint tmp_l = top3; float tmp_t = t3;
          top3 = ev_lamp; t3 = ev_t;
          ev_lamp = tmp_l; ev_t = tmp_t;
        }
        if (ev_lamp != ~0u && ev_t > 0.0) {
          tail.w_sum += ev_t;
          if (Random(state) * tail.w_sum < ev_t) {
            tail.lamp = ev_lamp;
            tail_target = ev_t;
          }
        }
      }
      if (few) {
        const float weak = kWeakLamp * (t0 + t1 + t2 + t3 + tail.w_sum);
        [unroll] for (uint k = 1u; k < 4u; ++k) {
          const uint lamp_i = k == 1u ? top1 : k == 2u ? top2 : top3;
          const float t = k == 1u ? t1 : k == 2u ? t2 : t3;
          if (lamp_i == ~0u || !(t < weak)) continue;
          tail.w_sum += t;
          if (Random(state) * tail.w_sum < t) {
            tail.lamp = lamp_i;
            tail_target = t;
          }
          if (k == 1u) top1 = ~0u;
          else if (k == 2u) top2 = ~0u;
          else top3 = ~0u;
        }
      }
      tail.W = tail.lamp != ~0u && tail_target > 0.0 ? tail.w_sum / tail_target : 0.0;
#if DIRECT_GUIDED
      // The weak ones and those off the list share a ray, a body's pixel always, another as they are worth it. The latter
      // are asked as often as their share of the light says, but for no more than GUIDE_HIDDEN_SHARE of what is seen.
      if (others.w_sum > 0.0) {
        const float shown = t0 + t1 + t2 + t3 + tail.w_sum;
        const float most = max(GUIDE_HIDDEN_SHARE * shown, kGuideDim / max(pre_exposure, 1e-6));
        const float as = min(others.w_sum, most);
        const float range = max(tail.w_sum + as, body ? 0.0 : GUIDE_ASK * shown);
        const float u = Random(state) * range;
        if (u < as) {
          tail.lamp = others.lamp;
          tail_target = others_target;
          tail.W = (others.w_sum / others_target) * (range / as);
        } else if (u < as + tail.w_sum) {
          tail.W *= range / tail.w_sum;
        } else {
          tail.lamp = ~0u;
          tail.W = 0.0;
        }
      }
#endif

      mine = EmptyDiReservoir();
      mine.M = 1.0;
      float win_target = 0.0;
      const uint more = BodyRaysLog2(s.model, body, (flags >> kPairsShift) & 3u);  // log2, to the two strongest
      [loop] for (uint slot = 0u; slot < 5u; ++slot) {
        const uint l_idx =
            slot == 0u ? top0 : (slot == 1u ? top1 : (slot == 2u ? top2 : (slot == 3u ? top3 : tail.lamp)));
        const float l_t =
            slot == 0u ? t0 : (slot == 1u ? t1 : (slot == 2u ? t2 : (slot == 3u ? t3 : tail_target)));
        const float l_w = slot < 4u ? 1.0 : tail.W;
        if (l_idx == ~0u || !(l_w > 0.0)) continue;
        state = Hash(state ^ (0x7A3Du + slot * 0x9E37u));
        const uint rays_log2 = slot < 2u ? more : 0u;
        const uint l_seed =
            body || few ? NetSeed(pixel, l_idx, 0u, rays_log2 > 1u ? rays_log2 : 0u) : (state >> 20) & 0xFFFu;
        float4 rows[7];
        float3 d_l, s_l;
        if (s.model == kGameEye) {
          LampToRows(l_idx, rows);
          s.contact = EyeContactShadow(pixel, surface, normalize(TranslateLight(rows[1].xyz, pre) - surface));
        }
        DiRadianceSplit(s, surface, pre, l_idx, rows, d_l, s_l);
        uint seen = kUnlit;
        float lets = 1.0;
        if (any(d_l + s_l > 0)) {
          seen = LampVisibility(rows, surface, dist_p, s, pre, l_seed, unshadowed_fallback, lets);
          if (rays_log2 != 0u) {
            float sum = seen == kSeen ? lets : 0.0;
            [loop] for (uint i = 1u; i < 1u << rays_log2; ++i) {
              const uint seed = rays_log2 == 1u ? l_seed ^ kOppositeSeed : NetSeed(pixel, l_idx, i, rays_log2);
              float share;
              if (LampVisibility(rows, surface, dist_p, s, pre, seed, unshadowed_fallback, share) == kSeen) sum += share;
            }
            lets = sum / float(1u << rays_log2);
            if (sum > 0.0) seen = kSeen;
          }
        }
        if (!body && hidden.lamp == ~0u && MayOpen(seen, l_idx, moves)) {
          hidden.lamp = l_idx;
          hidden.seed = l_seed;
        }
        if (seen == kSeen) {
#if DIRECT_GUIDED
          NoteSeen(l_idx);
#endif
          total_diffuse += d_l * (l_w * lets);
          total_light += (d_l + s_l) * (l_w * lets);
          const float rw = l_t * l_w;
          mine.w_sum += rw;
          if (rw > 0.0 && Random(state) * mine.w_sum < rw) {
            mine.lamp = l_idx;
            mine.seed = l_seed;
            win_target = l_t;
          }
        }
      }
      mine.W = mine.lamp != ~0u && win_target > 0.0 ? mine.w_sum / win_target : 0.0;
      if (body) mine = EmptyDiReservoir();
    } else {
      bool two_samples = disoccluded || body;
      mine.M = 1.0;
      float mine_target = 0.0;
      DiReservoir extra = EmptyDiReservoir();
      float extra_target = 0.0;
      if (has_lamps) {
        if ((flags & kFlagNoGlossyRis) == 0 && try_temporal && glossy_or_metal && fast_moving) two_samples = true;
        const uint base_cand = max(di_candidates, 1u);
        const uint n_cand = two_samples ? base_cand * 2u : base_cand;
        const bool all_in_cell = count <= max(n_cand, 32u) || (two_samples && count <= 64u);
        const uint iters = all_in_cell ? count : n_cand;
        const float inv_pdf = all_in_cell ? 1.0 : float(count) / float(n_cand);
        if (two_samples) extra.M = 1.0;
        [loop] for (uint k = 0; k < iters; ++k) {
          const uint idx = all_in_cell ? k : min(uint(Random(state) * float(count)), count - 1u);
          const uint lamp_i = LampOfCell(cell, idx);
          const float target = DiTarget(s, surface, pre, lamp_i);
          const float w = target * inv_pdf;
          mine.w_sum += w;
          if (w > 0 && Random(state) * mine.w_sum < w) {
            mine.lamp = lamp_i;
            mine_target = target;
          }
          if (two_samples && all_in_cell) {
            extra.w_sum += w;
            if (w > 0 && Random(state) * extra.w_sum < w) {
              extra.lamp = lamp_i;
              extra_target = target;
            }
          }
        }
        mine.W = mine.lamp != ~0u && mine_target > 0 ? mine.w_sum / mine_target : 0.0;

        if (two_samples && !all_in_cell) {
          [loop] for (uint k = 0; k < iters; ++k) {
            const uint idx = min(uint(Random(state) * float(count)), count - 1u);
            const uint lamp_i = LampOfCell(cell, idx);
            const float target = DiTarget(s, surface, pre, lamp_i);
            const float w = target * inv_pdf;
            extra.w_sum += w;
            if (w > 0 && Random(state) * extra.w_sum < w) {
              extra.lamp = lamp_i;
              extra_target = target;
            }
          }
        }
        if (two_samples) extra.W = extra.lamp != ~0u && extra_target > 0 ? extra.w_sum / extra_target : 0.0;
      }

      // Unbiased Pairwise MIS visibility reuse (Wyman et al. 2023, Alg. 6): test visibility of mine and r0 at p BEFORE
      // combining, weight each stream by its own bounded MIS weight m_i in [0, 1] (eliminating the 21x shadow-edge
      // MIS firefly spike and occluded-neighbor blackouts), and evaluate exact GameShade ONCE on the winning lamp.
      bool mine_vis = false;
      uint opposite_seed = ~0u;
      if (mine.lamp != ~0u && mine.W > 0.0) {
        state = Hash(state ^ 0x7A3Du);
        mine.seed = (state >> 20) & 0xFFFu;
        // When both draws chose the same emitter, pair opposite points of
        // its disc. Toggle half a turn in the six angle bits. Do this before
        // visibility, since a blocked first point must still have a partner.
        if (mine.lamp == extra.lamp) opposite_seed = mine.seed ^ 0x800u;
        float4 rows[7];
        LampToRows(mine.lamp, rows);
        const uint seen = LampVisibility(rows, surface, dist_p, s, pre, mine.seed, unshadowed_fallback);
        if (seen == kSeen) {
          mine_vis = true;
        } else {
          if (MayOpen(seen, mine.lamp, moves)) {
            hidden.lamp = mine.lamp;
            hidden.seed = mine.seed;
          }
          mine.lamp = ~0u;
          mine.seed = 0u;
          mine.W = 0.0;
          mine_target = 0.0;
        }
      }

      const float cap_eff = (fast_moving && glossy_or_metal) ? min(di_m_cap, 4.0) : di_m_cap;
      if (got0 && got1) {
        r0.M = min(r0.M, cap_eff * 0.5);
        r1.M = min(r1.M, cap_eff * 0.5);
      } else if (got0) {
        r0.M = min(r0.M, cap_eff);
      } else if (got1) {
        r1.M = min(r1.M, cap_eff);
      }
      const float m_sum = (got0 ? r0.M : 0.0) + (got1 ? r1.M : 0.0);

      float comb_target = mine_vis ? mine_target : 0.0;
      if (m_sum > 0.0) {
        DiReservoir comb = EmptyDiReservoir();
        comb_target = 0.0;
        float m_c = 0.0;
        uint prev_vis_lamp = ~0u;
        uint prev_vis_seed = 0u;
        float prev_vis_t = 0.0;

        // Compact 2-tap Pairwise MIS loop (keeps DXIL lean & 0 B alloca): ni=0 shifted 2x2 temporal, ni=1 spatial.
        [loop] for (uint ni = 0u; ni < 2u; ++ni) {
          const bool got_n = ni == 0u ? got0 : got1;
          if (!got_n) continue;
          DiReservoir rn = r0;
          if (ni != 0u) rn = r1;
          const bool moved_n = ni == 0u ? moved0 : true;
          const uint2 qn_pixel = ni == 0u ? q0_pixel : q1_pixel;

          bool vis_n = false;
          float tn = 0.0;
          if (rn.lamp != ~0u && rn.W > 0.0) {
            if (mine_vis && rn.lamp == mine.lamp && rn.seed == mine.seed) {
              tn = mine_target;
              vis_n = true;
            } else if (prev_vis_lamp != ~0u && rn.lamp == prev_vis_lamp && rn.seed == prev_vis_seed) {
              tn = prev_vis_t;
              vis_n = true;
            } else {
              tn = DiTarget(s, surface, pre, rn.lamp);
              if (tn > 0.0) {
                float4 rows[7];
                LampToRows(rn.lamp, rows);
                const uint seen = LampVisibility(rows, surface, dist_p, s, pre, rn.seed, unshadowed_fallback);
                vis_n = seen == kSeen;
                if (hidden.lamp == ~0u && MayOpen(seen, rn.lamp, moves)) {
                  hidden.lamp = rn.lamp;
                  hidden.seed = rn.seed;
                }
              }
            }
          }
          if (vis_n && ni == 0u) {
            prev_vis_lamp = rn.lamp;
            prev_vis_seed = rn.seed;
            prev_vis_t = tn;
          }

          GameSurface s_qn = s;
          float3 surf_qn = surface;
          if (moved_n && (mine_vis || vis_n)) DirectTargetSurfaceAt(qn_pixel, s_qn, surf_qn);

          // (Each sample weighed by what the history could have found, by the lamps of then: DiTargetThen.)
          if (vis_n) {
            const float psn = DiTargetThen(s_qn, surf_qn, pre, rn.lamp,
                                           moved_n ? DiTarget(s_qn, surf_qn, pre, rn.lamp) : tn);
            const float denom_n = mine.M * tn + m_sum * psn;
            const float mn = denom_n > 0.0 ? (rn.M * psn) / denom_n : 0.0;
            const float wn = mn * tn * rn.W;
            comb.w_sum += wn;
            if (wn > 0.0 && Random(state) * comb.w_sum < wn) {
              comb.lamp = rn.lamp;
              comb.seed = rn.seed;
              comb_target = tn;
            }
          }

          if (mine_vis) {
            float ps_cn = DiTargetThen(s_qn, surf_qn, pre, mine.lamp,
                                       moved_n ? DiTarget(s_qn, surf_qn, pre, mine.lamp) : mine_target);
            if (moved_n) {
              if (ps_cn > 0.0 && !(vis_n && rn.lamp == mine.lamp && rn.seed == mine.seed)) {
                float4 rows[7];
                LampToRows(mine.lamp, rows);
                g_pixel = qn_pixel;
                if (!LampVisible(rows, surf_qn, length(surf_qn - eye), s_qn, pre, mine.seed, unshadowed_fallback))
                  ps_cn = 0.0;
                g_pixel = pixel;
              }
            }
            const float denom_c = mine.M * mine_target + m_sum * ps_cn;
            const float mcn = denom_c > 0.0 ? (mine.M * mine_target) / denom_c : 1.0;
            m_c += (rn.M / m_sum) * mcn;
          }
        }

        if (mine_vis) {
          const float w_c = m_c * mine_target * mine.W;
          comb.w_sum += w_c;
          if (w_c > 0.0 && Random(state) * comb.w_sum < w_c) {
            comb.lamp = mine.lamp;
            comb.seed = mine.seed;
            comb_target = mine_target;
          }
        }

        comb.M = mine.M + m_sum;
        if (comb.lamp != ~0u && comb_target > 0.0) {
          const float w = comb.w_sum / comb_target;
          comb.W = isfinite(w) ? w : 0.0;
        }
        mine = comb;
      }

      float3 comb_diff = 0, comb_spec = 0;
      const bool need_lamp_shade = (mine.lamp != ~0u && mine.W > 0.0) || (two_samples && extra.lamp != ~0u && extra.W > 0.0);
      if (need_lamp_shade) FinishGameSurface(pixel, s);
      if (mine.lamp != ~0u && mine.W > 0.0) {
        float4 rows[7];
        float3 wd, ws;
        DiRadianceSplit(s, surface, pre, mine.lamp, rows, wd, ws);
        comb_diff = wd * mine.W;
        comb_spec = ws * mine.W;
      }

      if (two_samples) {
        float3 ex_diff = 0, ex_spec = 0;
        if (extra.lamp != ~0u && extra.W > 0) {
          state = Hash(state ^ 0x9E37u);
          extra.seed = opposite_seed != ~0u ? opposite_seed : (state >> 20) & 0xFFFu;
          float4 rows[7];
          float3 d_e, s_e;
          DiRadianceSplit(s, surface, pre, extra.lamp, rows, d_e, s_e);
          uint seen = kUnlit;
          if (any(d_e + s_e > 0))
            seen = LampVisibility(rows, surface, dist_p, s, pre, extra.seed, unshadowed_fallback);
          if (seen == kSeen) {
            ex_diff = d_e * extra.W;
            ex_spec = s_e * extra.W;
          } else {
            if (hidden.lamp == ~0u && MayOpen(seen, extra.lamp, moves)) {
              hidden.lamp = extra.lamp;
              hidden.seed = extra.seed;
            }
            extra.lamp = ~0u;
            extra.seed = 0u;
            extra.W = 0.0;
            extra_target = 0.0;
          }
        }
        total_diffuse += 0.5 * (comb_diff + ex_diff);
        total_light += 0.5 * (comb_diff + comb_spec + ex_diff + ex_spec);

        if (disoccluded) {
          DiReservoir comb = EmptyDiReservoir();
          const float w1 = comb_target * mine.W;
          const float w2 = extra_target * extra.W;
          comb.w_sum = w1 + w2;
          comb.M = 2.0;
          bool took_extra = false;
          if (w1 > 0) {
            comb.lamp = mine.lamp;
            comb.seed = mine.seed;
          }
          if (w2 > 0 && Random(state) * comb.w_sum < w2) {
            comb.lamp = extra.lamp;
            comb.seed = extra.seed;
            took_extra = true;
          }
          if (comb.lamp != ~0u) {
            const float target = took_extra ? extra_target : comb_target;
            const float w = target > 0 ? (comb.w_sum / target) * 0.5 : 0.0;
            comb.W = isfinite(w) ? w : 0.0;
          }
          mine = comb;
        }
      } else {
        total_diffuse += comb_diff;
        total_light += comb_diff + comb_spec;
      }
    }
  }
  if (unshadowed_fallback) {
    mine = EmptyDiReservoir();
    hidden = NoneHidden();
  }
#if DIRECT_GUIDED
  StoreSeen(at);
#else
  StoreHistoryEntry(write_base + at * kHistoryEntryBytes, mine, hidden, unshadowed_fallback ? 0.0 : dist_p, s.n,
                    s.model);
#endif

  // --- Sun direct light (1 soft-disc shadow ray, a body's 2; 4 stratified rays on fast-moving/disoccluded pixels and
  // in a cut's first frame) ---
  const float sun_scale = (flags & kFlagSunScaled) != 0 ? SunScale(-s.v) : 1.0;
  if ((flags & kFlagHasSun) != 0 && sun_scale > 0 && any(sun_rows[2].xyz > 0)) {
    const uint sun_rays = fast_moving ? 4u : (body ? 2u : 1u);
    const float sun_vis = sun_scale * SunVisibility(pixel, surface, dist_p, s, sun_rays, unshadowed_fallback);
    if (sun_vis > 0) {
      if (s.contact == 0.0) FinishGameSurface(pixel, s);
      if (s.model == kGameEye) s.contact = EyeContactShadow(pixel, surface, sun_rows[3].xyz);
      float3 sun_diff, sun_spec;
      GameSunRadiance(s, sun_rows, 1.0, sun_diff, sun_spec);
      total_diffuse += sun_vis * sun_diff;
      total_light += sun_vis * (sun_diff + sun_spec);
    }
  }

  // Tests (bits 64 and 32, the toggle `blockers`): what stops the light of the pixel's strongest lamp on the way to a
  // point of its disc. 64: red a character, green another moving thing, blue the set, from 0.3 right at the pixel to 1
  // at the lamp. 32: white where the lamp's own middle does not see that point either, a third where it does. Both: the
  // pixels of a body, a third by the game's model and white what is drawn on the skin (BodyPixel).
  if ((test_bits & 96u) == 96u) {
    total_light = body ? (IsBody(s.model) ? 0.1 : 0.3) / max(pre_exposure, 1e-6) : 0.0;
    total_diffuse = 0;
  } else if ((test_bits & 96u) != 0) {
    LampLists cell;
    uint strongest = ~0u;
    float best = 0.0;
    if (LampCell(surface - pre, cell))
      for (uint k = 0; k < min(cell.own, 256u); ++k) {
        const uint lamp_i = LampOfCell(cell, k);
        const float target_i = DiTarget(s, surface, pre, lamp_i);
        if (target_i > best) {
          best = target_i;
          strongest = lamp_i;
        }
      }
    float3 shown = 0;
    if (strongest != ~0u) {
      float4 rows[7];
      LampToRows(strongest, rows);
      RayDesc ray;
      uint blocks;
      float3 light_pos, target;
      const uint seed = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame ^ 0x51D7u))) & 0xFFFu;
      if (LampRay(rows, surface, dist_p, s, pre, seed, ray, blocks, light_pos, target) == kHidden) {
        RayQuery<RAY_FLAG_NONE> query;
        TraceScene(query, ray, blocks);
        if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
          const float at_t = query.CommittedRayT() / ray.TMax;
          const bool body_hit = (query.CommittedInstanceContributionToHitGroupIndex() & 1u) != 0;
          shown = body_hit ? float3(1, 0, 0)
                           : (query.CommittedInstanceIndex() >= first_mover ? float3(0, 1, 0) : float3(0, 0, 1));
          shown *= 0.3 + 0.7 * at_t;
          if ((test_bits & 32u) != 0) {
            RayDesc across;
            across.Origin = light_pos;
            across.Direction = normalize(target - light_pos);
            across.TMin = 0;
            across.TMax = length(target - light_pos);
            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> behind;
            TraceScene(behind, across, blocks);
            shown = behind.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 1.0 : 1.0 / 3.0;
          }
        }
      }
    }
    total_light = shown * (0.3 / max(pre_exposure, 1e-6));
    total_diffuse = 0;
  }

  if ((test_bits & 1u) != 0) total_light = total_diffuse = 0;  // (a picture of path_indirect.hlsl alone)
  // Test (bit 128): the game's velocity as our direct light, to see which pixels it calls moving on their own (a
  // character, a weapon on its back) and how far a frame: none black, the others a grey that grows with the pixels
  // moved (white from 20).
  if ((test_bits & 128u) != 0) {
    const float2 v = (flags & kFlagVelocity) != 0 ? Velocity.Load(int3(pixel, 0)).xy : 0.0;
    const float2 moved = (v - 32768.0 / 65535.0) * 4.00018310546875 * 0.5 * float2(rect_size);
    total_light = v.x != 0.0 ? (0.05 + 0.25 * saturate(length(moved) / 20.0)) / max(pre_exposure, 1e-6) : 0.0;
    total_diffuse = 0;
  }

#if TEST_OUT
  const uint out_off = at * 16;
  if (test_accumulate != 0) {
    const float3 prev = asfloat(TestOut.Load3(out_off));
    TestOut.Store4(out_off, uint4(asuint(prev + total_light), asuint(dot(total_light, kDirectLum))));
  } else {
    TestOut.Store4(out_off, uint4(asuint(total_light), asuint(dot(total_light, kDirectLum))));
  }
#else
  if (any(total_light > 0)) {
    const float4 cur = SceneColor[pixel];
    // Match FF7 Rebirth's deferred light shaders (eid_21783 / eid_23925) and Composite (eid_36196): accumulate
    // pre-exposed diffuse luminance into SceneColor.a so PostProcessSubsurface splits white-encoded skin/eye diffuse
    // (to be SSS-blurred and multiplied by GBufferC albedo) from un-tinted specular.
    SceneColor[pixel] =
        float4(cur.rgb + total_light * pre_exposure, cur.a + dot(total_diffuse, kDirectLum) * pre_exposure);
  }
#endif
}

#if DIRECT_GUIDED
// A tile's list for the next frame: what the pixels of the 16 x 16 round its middle saw, every other one, then what was on
// it before and has frames left; of too many, those seen last by the most. A table of 32 by the lamp's index.
static const uint kGuideTable = 32u;
groupshared uint g_table_lamp[kGuideTable];
groupshared uint g_table_life[kGuideTable];
groupshared uint g_table_votes[kGuideTable];

void GuidePut(uint lamp, uint life) {
  if (lamp >= lamp_count || lamp >= 0xFFFFu) return;
  const uint first = (lamp * 0x9E3779B1u) >> 27;
  [loop] for (uint i = 0; i < 8u; ++i) {
    const uint slot = (first + i) & (kGuideTable - 1u);
    uint had;
    InterlockedCompareExchange(g_table_lamp[slot], 0u, lamp + 1u, had);
    if (had == 0u || had == lamp + 1u) {
      InterlockedMax(g_table_life[slot], life);
      if (life == kGuideLife) InterlockedAdd(g_table_votes[slot], 1u);
      return;
    }
  }
}

[numthreads(8, 8, 1)] void DirectLightGuide(uint3 group : SV_GroupID, uint index : SV_GroupIndex) {
  if (index < kGuideTable) {
    g_table_lamp[index] = 0u;
    g_table_life[index] = 0u;
    g_table_votes[index] = 0u;
  }
  GroupMemoryBarrierWithGroupSync();
  const int2 rect = int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint parity = State.Load(96) & 1u;
  const uint2 tiles = GuideTiles();
  [unroll] for (uint half = 0; half < 2u; ++half) {
    const uint2 of = uint2((index & 7u) * 2u, (index >> 3) + half * 8u);
    const int2 at = int2(group.xy * 8u + of) - 4 + int2((of.y + frame) & 1u, 0);
    if (any(at < 0) || any(at >= rect)) continue;
    const uint2 seen = State.Load2(128u + (uint(at.y) * width + uint(at.x)) * 8u);
    GuidePut(seen.x & 0xFFFFu, kGuideLife);
    GuidePut(seen.x >> 16, kGuideLife);
    GuidePut(seen.y & 0xFFFFu, kGuideLife);
    GuidePut(seen.y >> 16, kGuideLife);
  }
  if (index < kGuideEntries && (flags & (kFlagFresh | kFlagCut)) == 0) {
    const uint2 middle = min(group.xy * 8u + 4u, uint2(rect - 1));
    float3 place, n;
    uint model;
    float2 last;
    float expected;
    if (DirectGeomAt(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + middle, place, n, model) &&
        LastViewPixel(place - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, uint2(rect), last, expected)) {
      const int2 q = int2(floor(last + 0.5));
      if (all(q >= 0) && all(q < rect)) {
        const uint entry = State.Load(GuideListAt(parity, uint2(q) >> 3) + index * 4u);
        if ((entry >> 16) > 1u) {
          uint lamp = entry & 0xFFFFu;
          if ((flags & kFlagRemap) != 0) lamp = lamp < prev_lamp_count ? LampRemap.Load(lamp * 4) : ~0u;
          GuidePut(lamp, (entry >> 16) - 1u);
        }
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (index >= kGuideTable) return;
  // Each its own place: after those with a greater rank.
  const uint to = GuideListAt(parity ^ 1u, group.xy);
  const uint mine = (g_table_life[index] << 16) | g_table_votes[index];
  uint before = 0, all_of = 0;
  [loop] for (uint slot = 0; slot < kGuideTable; ++slot) {
    const uint rank = (g_table_life[slot] << 16) | g_table_votes[slot];
    if (rank == 0u) continue;
    ++all_of;
    if (rank > mine || (rank == mine && slot < index)) ++before;
  }
  if (mine != 0u && before < kGuideEntries)
    State.Store(to + before * 4u, (g_table_lamp[index] - 1u) | (g_table_life[index] << 16));
  if (index < kGuideEntries && index >= all_of) State.Store(to + index * 4u, 0u);
}
#endif

// Updates PrevView at State[0..127] and flips history parity for the next frame.
[numthreads(1, 1, 1)] void DirectLightFinish(uint3 id : SV_DispatchThreadID) {
  if (id.x != 0 || id.y != 0) return;
  const uint fit_cur = Fit.Load(0);
  const uint fit_prev = (flags & kFlagCheckPrevFit) != 0 ? Fit.Load(kFitPrevVerdictWord * 4u) : fit_cur;
  const bool worked = fit_cur == 0 && fit_prev == 0;
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint parity = State.Load(96) & 1u;
  [unroll] for (uint r = 0; r < 4; ++r)
    State.Store4(r * 16, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + r]));
  State.Store3(64, asuint(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz));
  State.Store3(80, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz));
  State.Store4(96, uint4(worked ? (parity ^ 1u) : parity, worked ? 1u : 0u, rect.x | (rect.y << 16), 0u));
}
