// The direct light of the lamps and the sun, both modes': one pass over the picture, writing `(lamps + sun) *
// PreExposure` additively into the game's SceneColor UAV (`OutTextureColor`) right before the ambient/reflection
// composite (when Fit == 0).
//   - DirectLightPT (cs_6_5, 8x8): the strongest lamps a pixel's surroundings saw a moment ago by a ray each, all others
//     by one they share (direct_guide.hlsli); skin, eyes and hair go through every lamp (IsBody). Then the sun, 1 ray
//     to a point of its disc, 2 on a body, 4 where the picture has not held the pixel for long (NewlySeen).
//   - No light is carried from frame to frame: only which lamps were seen, and how far away each pixel was. What the
//     lists cannot know (a camera cut, a lamp switched on) costs a frame's grain, never its light.
//   - DirectLightGuide (cs_6_5, 8x8): each tile's list for the next frame.
//   - DirectLightFinish (cs_6_5, 1x1): stores PrevView (RememberView layout) and flips State's parity.
//   - TEST_OUT=1: offline test form writing un-pre-exposed RGB float3 to TestOut (u2, 16 B/px) and luminance to
//     TestOut's second plane, skipping SceneColor UAV.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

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
ByteAddressBuffer LampsIn : register(t14);       // lamps::Lamp records (64 B each) + world grid
// prev_lamp_count words: each of the last frame's lamps' index now (~0u gone); then lamp_count: each lamp's index
// then (~0u it was not there).
ByteAddressBuffer LampRemap : register(t15);

ByteAddressBuffer SkyLevelIn : register(t16);    // the sky's buffer: the level's shadow map in it (sun_map.hlsli)
RWByteAddressBuffer State : register(u0);        // direct_light_shared.h, kStateView
RWByteAddressBuffer Fit : register(u1);          // scene_fit.hlsl's verdict: word 0 == 0 when fits
RWByteAddressBuffer TestOut : register(u2);      // TEST_OUT=1: float4 RGB + luminance plane
#if !TEST_OUT
RWTexture2D<float4> SceneColor : register(u3);   // game's OutTextureColor UAV
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS_SUN];
};

#include "direct/direct_light_shared.h"

cbuffer Constants : register(b0, space99) {
  FF7RT_DIRECT_LIGHT_CONSTANTS_FIELDS
};

static const uint kCasters = 0x01;  // InstanceMask bits (draws.hpp)

#include "lighting/alpha.hlsli"
#include "lighting/scene_rays.hlsli"
#define FF7RT_PIXEL_MARKS Fit
#include "lighting/surface_rays.hlsli"
#include "lighting/hair_light.hlsli"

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

#include "direct/direct_light.hlsli"
#include "lamps/lamp_grid.hlsli"
#include "lamps/lamp_light.hlsli"
#include "direct/sun_map.hlsli"
#include "direct/sun_scale.hlsli"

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
// and wetness pow): ~2x cheaper than full DirectSurfaceAt while giving exact inputs to DiTarget and LampVisibility.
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

// What a lamp's light here is worth, about: for the choice of the lamps to ask. Above 0 wherever GameShade is.
float DiTarget(GameSurface s, float3 surface, float3 pre, uint lamp_idx) {
  const bool lit_model = s.model == kGameDefaultLit || s.model == kGameSubsurfaceProfile ||
                         s.model == kGamePreintegratedSkin || s.model == kGameEye || s.model == kGameHair ||
                         s.model == kGameCloth;
  if (!lit_model) return 0.0;
  const uint at = lamp_idx * 64;
  const float4 a = asfloat(LampsIn.Load4(at));
  const float3 to = TranslateLight(a.xyz, pre) - surface;
  const float dist_sqr = dot(to, to);
  const float q = (a.w * a.w) * dist_sqr;
  if (!(q < 1.0)) return 0.0;
  const float4 b = asfloat(LampsIn.Load4(at + 16));
  if (!(dist_sqr >= b.w * b.w)) return 0.0;
  const uint2 spot_and_marks = LampsIn.Load2(at + 48);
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
  const float4 c = asfloat(LampsIn.Load4(at + 32));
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

// Skin, eyes, hair, fur and brows (GameSurface's `body`). The game blurs the light on skin and eyes before Ray
// Reconstruction sees it, which turns a lamp found by lot into patches as wide as the blur: bruises, on a face. So
// they go through every lamp, and each of their brightest has its own ray every frame.

// A point of a lamp's disc, one of 2^log2_n: neighbours share the disc out evenly between them
// (NetPoint), so that the blur over them comes near the whole of it.
uint NetSeed(uint2 pixel, uint lamp_idx, uint i, uint log2_n) {
  const uint2 q = NetPoint(pixel, frame, kNetLamps + lamp_idx, i, log2_n);
  return (q.x >> 26) | ((q.y >> 26) << 6);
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

uint DistanceAt(uint parity, uint index) {
  return kStateView + (kDistancePlane + parity) * plane_bytes + index * 4u;
}

// Whether the picture has not held a pixel for long, so that Ray Reconstruction has no frames of it to go by: a cut's
// first frame, a place come into view, or something that moves over the picture on its own (a character running
// through a tree's shade).
bool NewlySeen(uint2 offset, uint2 rect, float3 world, float dist, uint parity) {
  float2 last;
  float expected;
  if ((flags & (kFlagFresh | kFlagCut)) != 0 || !LastViewPixel(world, rect, last, expected)) return true;
  float off = 0.02 * max(expected, 1.0) + 2.0;
  float2 moved;
  if ((flags & kFlagVelocity) != 0 && LastPixelByMotion(offset, rect, moved)) {
    if (length(moved - last) > 1.0 || length(float2(offset) - moved) > 4.0) return true;
    last = moved;
    expected = dist;
    off = 0.08 * max(dist, 1.0) + 8.0;
  }
  const int2 q = int2(floor(last + 0.5));
  if (any(q < 0) || any(q >= int2(rect))) return true;
  const float was = asfloat(State.Load(DistanceAt(parity, uint(q.y) * width + uint(q.x))));
  return !(was > 0.0) || abs(was - expected) > off;
}

// What a pixel is to a point of a lamp: out of its light, for the lamp's own reasons (its reach, its cone, the surface
// facing away); in it with nothing that could stand between; or a ray is to say.
static const uint kUnlit = 0u, kSeen = 1u, kAsk = 2u;

// Soft lamp visibility (matching local_shadow.hlsl's LocalVisibilityOf).
// Deterministic for a given 12-bit disc_seed (64x64 equal-area disc sample).
//
// The pixel being lit: its rays start over its surface or over our copy of it (OverOurs).
static uint2 g_pixel;
// The point across the disc's middle from a seed's: half a turn of the angle, its bits 6-11.
static const uint kOppositeSeed = 1u << 11;

// The ray from a surface to that point: kUnlit or kSeen where none is needed, kAsk where `ray` is to be traced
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
  return kAsk;
}

// How much of its light that point brings: 0 where it is not seen, 1, or for a body what the hair in the way lets past
// (hair_light.hlsli).
float LampVisibility(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed,
                     bool skip_trace) {
  RayDesc ray;
  uint blocks;
  float3 light_pos, target;
  const uint asks = LampRay(rows, surface, cam_dist, s, pre, disc_seed, ray, blocks, light_pos, target);
  if (asks != kAsk || skip_trace) return asks == kUnlit ? 0.0 : 1.0;
  if (s.body) return LightThroughHair(ray, blocks, HairLets(hair));
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, blocks);
  return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(ray, blocks) ? 1.0 : 0.0;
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
      vis += LightThroughHair(ray, kCasters, HairLets(hair), FineDiffuse(s.model));
      continue;
    }
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, ray, kCasters);
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(ray, kCasters)) vis += 1.0;
  }
  return level * vis / float(n);
}

#include "direct/direct_guide.hlsli"

// One lamp drawn among many, each as often as its light here is worth (`target`); `sum` theirs in all.
struct DrawnLamp {
  uint lamp;
  float target, sum;
};

DrawnLamp NoLamp() {
  DrawnLamp d;
  d.lamp = ~0u;
  d.target = d.sum = 0.0;
  return d;
}

void Draw(inout DrawnLamp d, uint lamp, float target, float times, inout uint state) {
  d.sum += target * times;
  if (Random(state) * d.sum < target * times) {
    d.lamp = lamp;
    d.target = target;
  }
}

// A pixel's strongest lamps, the strongest first: `lamp` and `t` hold the one that falls out.
void KeepStrongest(inout uint4 top, inout float4 tops, uint slots, inout uint lamp, inout float t) {
  [unroll] for (uint i = 0; i < 4u; ++i) {
    if (i >= slots || !(t > tops[i])) continue;
    const uint was = top[i];
    const float was_t = tops[i];
    top[i] = lamp;
    tops[i] = t;
    lamp = was;
    t = was_t;
  }
}

static const float kWeakLamp = 0.05;  // less than this share of the place's light: drawn by lot among the weak

[numthreads(8, 8, 1)] void DirectLightPT(uint3 id : SV_DispatchThreadID) {
  const uint fit_cur = Fit.Load(0);
  const uint fit_prev = (flags & kFlagCheckPrevFit) != 0 ? Fit.Load(kFitPrevVerdictWord * 4u) : fit_cur;
  if (fit_prev != 0) return;
  // Transition frame (fit_prev == 0, fit_cur != 0), only where the judgement came after the lights (kFlagCheckPrevFit;
  // JudgeForLights): AtLightingDraw already skipped the game's lights using the
  // previous verdict while our scene no longer fits this view (e.g. Pause Menu / cutscene cut). Evaluate unshadowed
  // direct light for this single frame without tracing the mismatched TLAS.
  const bool unshadowed_fallback = fit_cur != 0;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint parity = State.Load(96) & 1u;
  const uint at = id.y * width + id.x;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  g_pixel = pixel;

  GameSurface s;
  float3 surface;
  if (!DirectTargetSurfaceAt(pixel, s, surface)) {
    StoreSeen(at);
    State.Store(DistanceAt(parity ^ 1u, at), 0u);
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

  // --- The lamps ---
  const bool body = BodyPixel(int2(pixel), s.model);
  s.body = body;
  LampLists cell = (LampLists)0;
  const uint count =
      lamp_count > 0 && (flags & kFlagSunOnly) == 0 && LampCell(surface - pre, cell) ? uint(cell.own) : 0u;
  if (count > 0) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x4D11u)));
    const uint slots = body || count <= kFewLamps ? 4u : GUIDE_SLOTS;
    Guide guide = (Guide)0;
    if (count > slots) guide = LoadGuide(surface - pre, rect_size, parity);
    FinishGameSurface(pixel, s);
    uint4 top = ~0u;
    float4 tops = 0.0;
    DrawnLamp weak = NoLamp();    // the listed ones that have no ray of their own
    DrawnLamp others = NoLamp();  // those not on the list
    // Where the cell has many, the listed ones and GUIDE_TRIES of all by lot, each for its part of the cell; a lamp of
    // the list that does not reach here has no target. (A body's pixel goes through them all: the game blurs its light into
    // patches.)
    const bool by_lot = !body && count > (guide.known ? GUIDE_WALK : kGuideWalkMost);
    const uint walk = by_lot ? kGuideEntries + GUIDE_TRIES : count;
    const float part = by_lot ? float(count) / GUIDE_TRIES : 1.0;
    [loop] for (uint k = 0; k < walk; ++k) {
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
      if (by_lot ? k >= kGuideEntries : guide.known && !Listed(guide, lamp_i, true)) {
        Draw(others, lamp_i, target, part, state);
        continue;
      }
      KeepStrongest(top, tops, slots, lamp_i, target);
      if (lamp_i != ~0u) Draw(weak, lamp_i, target, 1.0, state);
    }
    const float shown = dot(tops, 1.0) + weak.sum;
    if (!body) {
      [unroll] for (uint k = 1u; k < 4u; ++k) {
        if (top[k] == ~0u || !(tops[k] < kWeakLamp * shown)) continue;
        Draw(weak, top[k], tops[k], 1.0, state);
        top[k] = ~0u;
      }
    }
    // The weak ones and those off the list share a ray, a body's pixel always, another as they are worth it. The latter
    // are asked as often as their share of the light says, but for no more than GUIDE_HIDDEN_SHARE of what is seen.
    float weighs = weak.lamp != ~0u ? weak.sum / weak.target : 0.0;
    if (others.sum > 0.0) {
      const float most = max(GUIDE_HIDDEN_SHARE * shown, kGuideDim / max(pre_exposure, 1e-6));
      const float as = min(others.sum, most);
      const float range = max(weak.sum + as, body ? 0.0 : GUIDE_ASK * shown);
      const float u = Random(state) * range;
      if (u < as) {
        weak.lamp = others.lamp;
        weighs = (others.sum / others.target) * (range / as);
      } else if (u < as + weak.sum) {
        weighs *= range / weak.sum;
      } else {
        weak.lamp = ~0u;
      }
    }

    const uint more = BodyRaysLog2(s.model, body, (flags >> kPairsShift) & 3u);  // log2, to the two strongest
    [loop] for (uint slot = 0u; slot < 5u; ++slot) {
      const uint l_idx = slot < 4u ? top[slot] : weak.lamp;
      const float l_w = slot < 4u ? 1.0 : weighs;
      if (l_idx == ~0u || !(l_w > 0.0)) continue;
      const uint rays_log2 = slot < 2u ? more : 0u;
      const uint l_seed = NetSeed(pixel, l_idx, 0u, rays_log2 > 1u ? rays_log2 : 0u);
      float4 rows[7];
      float3 d_l, s_l;
      if (s.model == kGameEye) {
        LampToRows(l_idx, rows);
        s.contact = EyeContactShadow(pixel, surface, normalize(TranslateLight(rows[1].xyz, pre) - surface));
      }
      DiRadianceSplit(s, surface, pre, l_idx, rows, d_l, s_l);
      if (!any(d_l + s_l > 0)) continue;
      float lets = LampVisibility(rows, surface, dist_p, s, pre, l_seed, unshadowed_fallback);
      if (rays_log2 != 0u) {
        [loop] for (uint i = 1u; i < 1u << rays_log2; ++i) {
          const uint seed = rays_log2 == 1u ? l_seed ^ kOppositeSeed : NetSeed(pixel, l_idx, i, rays_log2);
          lets += LampVisibility(rows, surface, dist_p, s, pre, seed, unshadowed_fallback);
        }
        lets /= float(1u << rays_log2);
      }
      if (!(lets > 0.0)) continue;
      NoteSeen(l_idx);
      total_diffuse += d_l * (l_w * lets);
      total_light += (d_l + s_l) * (l_w * lets);
    }
  }
  StoreSeen(at);
  State.Store(DistanceAt(parity ^ 1u, at), asuint(dist_p));

  // --- The sun ---
  const float sun_scale = (flags & kFlagSunScaled) != 0 ? SunScale(-s.v) : 1.0;
  if ((flags & kFlagHasSun) != 0 && sun_scale > 0 && any(sun_rows[2].xyz > 0)) {
    const uint sun_rays = NewlySeen(id.xy, rect_size, surface - pre, dist_p, parity) ? 4u : (body ? 2u : 1u);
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
    LampLists here;
    uint strongest = ~0u;
    float best = 0.0;
    if (LampCell(surface - pre, here))
      for (uint k = 0; k < min(here.own, 256u); ++k) {
        const uint lamp_i = LampOfCell(here, k);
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
      if (LampRay(rows, surface, dist_p, s, pre, seed, ray, blocks, light_pos, target) == kAsk) {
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

// A tile's list for the next frame: what the pixels of the 16 x 16 round its middle saw, every other one, then what was on
// it before and has frames left; of too many, those seen last by the most.
// When the lamps fit in the 64 lanes, each lamp owns its slot. This removes
// insertion races and probe exhaustion in the crowded temporal-lighting test.
// Larger lists retain the bounded hash search. Compare lamp IDs on a tie so
// the winner does not depend on which lane first claimed a colliding slot.
static const uint kGuideTable = 32u;
static const uint kGuideLanes = 64u;
groupshared uint g_table_lamp[kGuideTable];
groupshared uint g_table_life[kGuideLanes];
groupshared uint g_table_votes[kGuideLanes];

void GuidePut(uint lamp, uint life) {
  if (lamp >= lamp_count || lamp >= 0xFFFFu) return;
  if (lamp_count <= kGuideLanes) {
    InterlockedMax(g_table_life[lamp], life);
    if (life == kGuideLife) InterlockedAdd(g_table_votes[lamp], 1u);
    return;
  }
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
  const bool dense = lamp_count <= kGuideLanes;
  const uint slots = dense ? max(kGuideEntries, lamp_count) : kGuideTable;
  if (index < kGuideTable) g_table_lamp[index] = 0u;
  g_table_life[index] = 0u;
  g_table_votes[index] = 0u;
  GroupMemoryBarrierWithGroupSync();
  const int2 rect = int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint parity = State.Load(96) & 1u;
  const uint2 tiles = GuideTiles();
  [unroll] for (uint half = 0; half < 2u; ++half) {
    const uint2 of = uint2((index & 7u) * 2u, (index >> 3) + half * 8u);
    const int2 at = int2(group.xy * 8u + of) - 4 + int2((of.y + frame) & 1u, 0);
    if (any(at < 0) || any(at >= rect)) continue;
    const uint2 seen = State.Load2(SeenAt(uint(at.y) * width + uint(at.x)));
    GuidePut(seen.x & 0xFFFFu, kGuideLife);
    GuidePut(seen.x >> 16, kGuideLife);
    GuidePut(seen.y & 0xFFFFu, kGuideLife);
    GuidePut(seen.y >> 16, kGuideLife);
  }
  if (index < kGuideEntries && (flags & (kFlagFresh | kFlagCut)) == 0) {
    const uint2 middle = min(group.xy * 8u + 4u, uint2(rect - 1));
    const int2 in_picture = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(middle);
    const float depth = Depth.Load(int3(in_picture, 0));
    float2 last;
    float expected;
    if (depth > 0 && LastViewPixel(SurfaceAt(in_picture, depth) - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz,
                                   uint2(rect), last, expected)) {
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
  if (index >= slots) return;
  // Each its own place: after those with a greater rank.
  const uint to = GuideListAt(parity ^ 1u, group.xy);
  const uint lamp = dense ? index : g_table_lamp[index & (kGuideTable - 1u)] - 1u;
  const uint mine = (g_table_life[index] << 16) | g_table_votes[index];
  uint before = 0, all_of = 0;
  [loop] for (uint slot = 0; slot < slots; ++slot) {
    const uint rank = (g_table_life[slot] << 16) | g_table_votes[slot];
    if (rank == 0u) continue;
    ++all_of;
    const uint other = dense ? slot : g_table_lamp[slot & (kGuideTable - 1u)] - 1u;
    if (rank > mine || (rank == mine && other < lamp)) ++before;
  }
  if (mine != 0u && before < kGuideEntries)
    State.Store(to + before * 4u, lamp | (g_table_life[index] << 16));
  if (index < kGuideEntries && index >= all_of) State.Store(to + index * 4u, 0u);
}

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
