// Stage 7 item 3: in-game path-traced direct light (ReSTIR DI Form B for local lamps + soft-disc sun shadow ray),
// writing `(lamps + sun) * PreExposure` additively into the game's SceneColor UAV (`OutTextureColor`) right before
// the ambient/reflection composite (when Fit == 0).
//   - DirectLightPT (cs_6_5, 8x8): fused Form B (RIS 8 + 2x2 permuted temporal reuse with motion-vector & PrevView
//     reprojection, PrevSurface validation, LampRemap, M cap 20, GBH; zero spatial reuse -> 0 B alloca) + 1 soft
//     lamp shadow ray + 1 soft sun disc shadow ray.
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
ByteAddressBuffer LampsIn : register(t14);       // lamps::Lamp records (64 B each) + world grid
ByteAddressBuffer LampRemap : register(t15);     // prev lamp index -> cur lamp index (~0u gone)

RWByteAddressBuffer State : register(u0);        // [0..127]: PrevView; [128..]: 2 ping-pong history slots (20 B/px)
RWByteAddressBuffer Fit : register(u1);          // scene_fit.hlsl's verdict: word 0 == 0 when fits
RWByteAddressBuffer TestOut : register(u2);      // TEST_OUT=1: float4 RGB + luminance plane
#if !TEST_OUT
RWTexture2D<float4> SceneColor : register(u3);   // game's OutTextureColor UAV
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};

cbuffer Constants : register(b0, space99) {
  float normal_bias;           // [0] cm
  float normal_scale;          // [1] per cm of distance from camera
  float light_bias;            // [2] cm
  float hair_bias;             // [3] cm
  uint alpha_records;          // [4]
  uint alpha_uv_slots;         // [5]
  uint alpha_mask_slots;       // [6]
  uint flags;                  // [7] kFlag*
  uint frame;                  // [8] View_StateFrameIndex
  uint lamp_count;             // [9] lamps in LampsIn
  uint di_candidates;          // [10] RIS candidate count (8)
  uint width;                  // [11] buffer row pitch in pixels
  uint height;                 // [12] buffer height in pixels
  uint history_stride_bytes;   // [13] byte size of one ping-pong history slot
  float di_m_cap;              // [14] temporal M cap (20)
  float lamp_clearance;        // [15] cm stopped short of lamp source (25)
  float pre_exposure;          // [16] View_PreExposure
  uint prev_lamp_count;        // [17] entries in LampRemap
  uint test_accumulate;        // [18] TEST_OUT: 1 to add into TestOut, 0 to overwrite
  uint pad0;                   // [19]
  float4 sun_rows[7];          // [20..47] sun's DeferredLightUniforms (112 B)
};

static const uint kFlagSoftLamp = 1u << 0;
static const uint kFlagSoftSun = 1u << 1;
static const uint kFlagTemporal = 1u << 2;
static const uint kFlagVelocity = 1u << 3;
static const uint kFlagRemap = 1u << 4;
static const uint kFlagHasSun = 1u << 5;
static const uint kFlagFresh = 1u << 6;
static const uint kFlagNoPermute = 1u << 7;
static const uint kFlagSunOnly = 1u << 8;
static const uint kFlagNoSsao = 1u << 9;
static const uint kFlagNoGlossyRis = 1u << 10;

static const uint kCasters = 0x01;
static const uint kHistoryEntryBytes = 20;

#include "alpha.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"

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

uint PackNormal(float3 d) {
  const uint2 q = uint2(saturate(DirectOctEncode(d) * 0.5 + 0.5) * 65535.0 + 0.5);
  return q.x | (q.y << 16);
}

float3 UnpackNormal(uint v) {
  return DirectOctDecode(float2(v & 0xFFFFu, v >> 16) / 65535.0 * 2.0 - 1.0);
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

void LoadHistoryEntry(uint byte_off, out DiReservoir r, out float prev_dist, out float3 prev_n, out uint prev_model) {
  const uint4 a = State.Load4(byte_off);
  const uint b = State.Load(byte_off + 16);
  r.lamp = a.x;
  r.W = asfloat(a.y);
  r.M = f16tof32(a.z & 0xFFFFu);
  r.w_sum = 0;
  prev_model = (a.z >> 16) & 15u;
  r.seed = a.z >> 20;
  prev_dist = asfloat(a.w);
  prev_n = UnpackNormal(b);
  if (!isfinite(r.W) || !isfinite(r.M) || !(r.M > 0)) {
    r.lamp = ~0u;
    r.seed = 0u;
    r.W = 0;
    r.M = 0;
  }
}

void StoreHistoryEntry(uint byte_off, DiReservoir r, float dist, float3 n, uint model) {
  const uint m_model_seed = (f32tof16(r.M) & 0xFFFFu) | ((model & 15u) << 16) | ((r.seed & 0xFFFu) << 20);
  State.Store4(byte_off, uint4(r.lamp, asuint(r.W), m_model_seed, asuint(dist)));
  State.Store(byte_off + 16, PackNormal(n));
}

void LampToRows(uint i, out float4 rows[7]) {
  const uint at = i * 64;
  const float4 a = asfloat(LampsIn.Load4(at));
  const float4 b = asfloat(LampsIn.Load4(at + 16));
  const float4 c = asfloat(LampsIn.Load4(at + 32));
  const float4 d = asfloat(LampsIn.Load4(at + 48));
  rows[0] = 0;
  rows[1] = a;
  rows[2] = float4(b.xyz, 0);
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
}

float DiTarget(GameSurface s, float3 surface, float3 pre, uint lamp_idx) {
  // Fast range + back-face + spot-cone reject ordered by 32 B L1 sectors: load a (+0) and b (+16) first, rejecting
  // out-of-range and back-facing lamps before touching the second 32 B sector (c +32, d +48) or GameShade.
  const uint at = lamp_idx * 64;
  const float4 a = asfloat(LampsIn.Load4(at));
  const float3 to = a.xyz + pre - surface;
  const float dist_sqr = dot(to, to);
  const float q = (a.w * a.w) * dist_sqr;
  if (!(q < 1.0)) return 0.0;
  const float4 b = asfloat(LampsIn.Load4(at + 16));
  if (!(dist_sqr >= b.w * b.w)) return 0.0;
  const float3 l = dist_sqr > 9.99999975e-05 ? to * rsqrt(dist_sqr) : float3(0, 0, 0);
  const float dist_c = max(9.99999975e-05, max(1.0, dist_sqr));
  const float falloff = 1.0 / dist_c;
  if ((s.model == kGameDefaultLit || s.model == kGameSubsurfaceProfile) && s.gd.b == 0.0) {
    const float nol_raw = dot(s.n, l);
    if (nol_raw <= 0.0 && (b.w <= 0.0 || nol_raw <= -sqrt(saturate(b.w * b.w * falloff)))) return 0.0;
  }
  float mask = 1.0 - q * q;
  mask *= mask;
  const float4 c = asfloat(LampsIn.Load4(at + 32));
  if (c.w > -2.0) {
    const float spot_cos = dot(l, c.xyz) - c.w;
    if (!(spot_cos > 0.0)) return 0.0;
    const float spot_scale = asfloat(LampsIn.Load(at + 48));
    const float spot = saturate(spot_cos * spot_scale);
    mask *= spot * spot;
    if (!(mask > 0.0)) return 0.0;
  }
  float3 diffuse, specular;
  GameShade(s, l, falloff, rsqrt(dist_c), b.w, 1.0, diffuse, specular);
  return dot((diffuse + specular) * (mask * b.xyz), kDirectLum);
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

// Soft lamp visibility (matching local_shadow.hlsl's LocalVisibilityOf).
// Deterministic for a given 12-bit disc_seed (64x64 equal-area disc sample) so ReSTIR DI visibility reuse satisfies
// V(X)^2 = V(X) across frames without soft-shadow penumbra darkening.
bool LampVisible(float4 rows[7], float3 surface, float cam_dist, GameSurface s, float3 pre, uint disc_seed) {
  const float inv_radius = rows[1].w;
  if (!(inv_radius > 0)) return false;
  const float3 light_pos = rows[1].xyz + pre;
  const float3 to_light = light_pos - surface;
  const float d2 = dot(to_light, to_light);
  if (!(d2 * inv_radius * inv_radius < 1.0) || !(d2 > 1e-4)) return false;
  const float d = sqrt(d2);
  const float3 l_dir = to_light / d;
  const float source_radius = max(0.0, rows[6].x);
  if (d <= source_radius) return true;
  const float spot_cos = rows[5].x;
  if (spot_cos > -2.0) {
    const float3 axis_raw = rows[3].xyz;
    const float axis_len2 = dot(axis_raw, axis_raw);
    if (axis_len2 > 1e-6 && dot(l_dir, axis_raw * rsqrt(axis_len2)) <= spot_cos) return false;
  }
  float3 origin;
  if (s.model == kGameHair) {
    origin = surface + l_dir * (hair_bias + normal_scale * cam_dist);
  } else {
    const float facing = dot(s.n, l_dir);
    const float sin_a = saturate(source_radius / max(d, 1.0));
    const bool lit_behind = s.model == 2u || s.model == kGamePreintegratedSkin || s.model == kGameSubsurfaceProfile ||
                            s.model == kGameEye || s.model == 6u;
    if (facing <= -sin_a && !lit_behind) return false;
    const float side = s.model == 6u && facing < 0 ? -1.0 : 1.0;
    origin = surface + s.n * (side * (normal_bias + normal_scale * cam_dist)) + l_dir * light_bias;
  }
  const float stop = max(max(0.0, lamp_clearance), source_radius * 1.2);
  float3 target = light_pos;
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
  if (!(tmax > 0)) return true;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = to_target / target_d;
  ray.TMin = 0;
  ray.TMax = tmax;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, kCasters);
  return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// Soft sun disc visibility (matching sun_shadow.hlsl's SunVisibility + ToSunDisc).
// Uses 1 ray on static pixels and 4 stratified sun-disc rays on fast-moving/disoccluded pixels (e.g. characters
// running through dappled foliage/pergola shadows where DLSS-RR has weak temporal history).
float SunVisibility(uint2 pixel, float3 surface, float cam_dist, GameSurface s, uint sun_rays) {
  const float3 to_sun_raw = sun_rows[3].xyz;
  const float sun_len2 = dot(to_sun_raw, to_sun_raw);
  if (!(sun_len2 > 1e-6)) return 0.0;
  const float3 to_sun = to_sun_raw * rsqrt(sun_len2);
  float3 origin;
  if (s.model == kGameHair) {
    origin = surface + to_sun * (hair_bias + normal_scale * cam_dist);
  } else {
    const float facing = dot(s.n, to_sun);
    const bool lit_behind = s.model == 2u || s.model == kGamePreintegratedSkin || s.model == kGameSubsurfaceProfile ||
                            s.model == kGameEye || s.model == 6u;
    if (facing <= 0 && !lit_behind) return 0.0;
    const float side = s.model == 6u && facing < 0 ? -1.0 : 1.0;
    origin = surface + s.n * (side * (normal_bias + normal_scale * cam_dist)) + to_sun * light_bias;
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
  uint vis = 0;
  [loop] for (uint k = 0; k < n; ++k) {
    float3 dir = to_sun;
    if (soft) {
      const uint h =
          Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x5E7Du + k * 0x9E37u))));
      const float u = float(h >> 8) * (1.0 / 16777216.0);
      const float v = float(Hash(h) >> 8) * (1.0 / 16777216.0);
      const float r = sqrt(n > 1u ? (float(k) + u) / float(n) : u) * tan_r;
      const float a = (n > 1u ? (float(k) + v) * (6.2831853 / float(n)) : 6.2831853 * v);
      dir = normalize(to_sun + r * (cos(a) * t + sin(a) * b));
    }
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = dir;
    ray.TMin = 0;
    ray.TMax = 1e7;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, ray, kCasters);
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) ++vis;
  }
  return float(vis) / float(n);
}

[numthreads(8, 8, 1)] void DirectLightPT(uint3 id : SV_DispatchThreadID) {
  if (Fit.Load(0) != 0) return;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint parity = State.Load(96) & 1u;
  const uint read_base = 128u + parity * history_stride_bytes;
  const uint write_base = 128u + (parity ^ 1u) * history_stride_bytes;
  const uint at = id.y * width + id.x;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;

  GameSurface s;
  float3 surface;
  if (!DirectSurfaceAt(pixel, s, surface)) {
    StoreHistoryEntry(write_base + at * kHistoryEntryBytes, EmptyDiReservoir(), 0.0, float3(0, 0, 1), 0u);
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

  // --- Local lamps via ReSTIR DI (Form B + unbiased visibility reuse) ---
  DiReservoir mine = EmptyDiReservoir();
  bool fast_moving = false;
  if (lamp_count > 0 && (flags & kFlagSunOnly) == 0) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x4D11u)));

    // Look up temporal history first so freshly disoccluded pixels (!same_surface) can use an unbiased 2-sample fallback.
    const bool try_temporal = (flags & kFlagTemporal) != 0 && (flags & kFlagFresh) == 0 && di_m_cap > 0;
    bool got_prev = false;
    bool same_surface = false;
    bool moved = false;
    DiReservoir last = EmptyDiReservoir();
    uint2 q_pixel = pixel;
    if (try_temporal) {
      uint2 p_src = id.xy;
      float3 surf_q = surface;
      float3 n_q = s.n;
      uint model_q = s.model;
      float dist_q = dist_p;
      if ((flags & kFlagNoPermute) == 0) {
        const uint perm =
            ((Hash(frame * 0x2C1B3C6Du ^ ((id.x >> 1) * 0x9E3779B1u) ^ ((id.y >> 1) * 0x85EBCA77u) ^ 0x51u) % 7u) + 1u) >>
            1u;
        const int2 permuted = int2(id.xy) ^ int2(perm & 1u, perm >> 1);
        if (any(permuted != int2(id.xy)) && all(permuted >= 0) && all(permuted < int2(rect_size))) {
          const uint2 qp = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(permuted);
          float3 sq_pos, sq_n;
          uint sq_model;
          if (DirectGeomAt(qp, sq_pos, sq_n, sq_model)) {
            const float dq = length(sq_pos - eye);
            if (DiSameGeom(s.model, s.n, surface, dist_p, sq_model, sq_n, sq_pos, dq)) {
              p_src = uint2(permuted);
              q_pixel = qp;
              surf_q = sq_pos;
              n_q = sq_n;
              model_q = sq_model;
              dist_q = dq;
              moved = true;
            }
          }
        }
      }

      // Reproject p_src into the previous frame; if permuted pixel misses previous frame, fall back to id.xy.
      [unroll] for (uint attempt = 0; attempt < 2; ++attempt) {
        if (attempt == 1) {
          if (got_prev || !moved) break;
          p_src = id.xy;
          q_pixel = pixel;
          surf_q = surface;
          n_q = s.n;
          model_q = s.model;
          dist_q = dist_p;
          moved = false;
        }
        float2 last_px;
        float expected;
        if (!LastViewPixel(surf_q - pre, rect_size, last_px, expected)) continue;
        bool by_motion = false;
        if ((flags & kFlagVelocity) != 0) {
          float2 moved_px;
          if (LastPixelByMotion(p_src, rect_size, moved_px)) {
            if (length(moved_px - last_px) > 1.0 || length(float2(p_src) + 0.5 - moved_px) > 4.0) fast_moving = true;
            last_px = moved_px;
            by_motion = true;
          }
        }
        const int2 q_prev = int2(floor(last_px + 0.5));
        if (any(q_prev < 0) || any(q_prev >= int2(rect_size))) continue;
        DiReservoir cand;
        float prev_dist;
        float3 prev_n;
        uint prev_model;
        LoadHistoryEntry(read_base + (uint(q_prev.y) * width + uint(q_prev.x)) * kHistoryEntryBytes, cand, prev_dist,
                         prev_n, prev_model);
        if (PrevGeomAgrees(n_q, model_q, by_motion ? dist_q : expected, prev_dist, prev_n, prev_model, by_motion)) {
          same_surface = true;
          if (cand.M > 0) {
            last = cand;
            got_prev = true;
          }
        }
      }
    }

    const bool disoccluded = try_temporal && !same_surface;
    const bool is_dynamic_px = (flags & kFlagVelocity) != 0 && Velocity.Load(int3(pixel, 0)).x != 0.0;
    if (disoccluded) fast_moving = true;
    const bool glossy_or_metal = s.gb.b.r > 0.25 || GameRoughness(s.gb.b, s.model) < 0.45;
    uint first, count, entries;
    const bool has_lamps = LampCell(surface - pre, true, first, count, entries) && count > 0;
    // Dynamic/disoccluded glossy & metallic surfaces (e.g. Cloud's swinging sword in 72-lamp lounges, <0.5% of screen):
    // evaluate the top-4 brightest lamps in the cell directly (weight 1.0, exact visibility, zero RIS variance or
    // occluded-lamp w_sum amplification) plus an unbiased residual RIS tail over the remaining lamps up to 256/cell,
    // streaming visible hits into an unbiased M=1 history reservoir for seamless transition when stopping.
    const bool exact_glossy = has_lamps && (is_dynamic_px || disoccluded) && glossy_or_metal &&
                              (flags & kFlagNoGlossyRis) == 0 && count <= 256u;
    if (exact_glossy) {
      uint top0 = ~0u, top1 = ~0u, top2 = ~0u, top3 = ~0u;
      float t0 = 0.0, t1 = 0.0, t2 = 0.0, t3 = 0.0;
      DiReservoir tail = EmptyDiReservoir();
      float tail_target = 0.0;
      [loop] for (uint k = 0; k < count; ++k) {
        const uint lamp_i = LampOfCell(entries, first, k);
        const float target = DiTarget(s, surface, pre, lamp_i);
        if (!(target > 0.0)) continue;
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
        if (ev_t > t2) {
          uint tmp_l = top2; float tmp_t = t2;
          top2 = ev_lamp; t2 = ev_t;
          ev_lamp = tmp_l; ev_t = tmp_t;
        }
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
      tail.W = tail.lamp != ~0u && tail_target > 0.0 ? tail.w_sum / tail_target : 0.0;

      mine = EmptyDiReservoir();
      mine.M = 1.0;
      float win_target = 0.0;
      [loop] for (uint slot = 0u; slot < 5u; ++slot) {
        const uint l_idx =
            slot == 0u ? top0 : (slot == 1u ? top1 : (slot == 2u ? top2 : (slot == 3u ? top3 : tail.lamp)));
        const float l_t =
            slot == 0u ? t0 : (slot == 1u ? t1 : (slot == 2u ? t2 : (slot == 3u ? t3 : tail_target)));
        const float l_w = slot < 4u ? 1.0 : tail.W;
        if (l_idx == ~0u || !(l_w > 0.0)) continue;
        state = Hash(state ^ (0x7A3Du + slot * 0x9E37u));
        const uint l_seed = (state >> 20) & 0xFFFu;
        float4 rows[7];
        float3 d_l, s_l;
        DiRadianceSplit(s, surface, pre, l_idx, rows, d_l, s_l);
        if (any(d_l + s_l > 0) && LampVisible(rows, surface, dist_p, s, pre, l_seed)) {
          total_diffuse += d_l * l_w;
          total_light += (d_l + s_l) * l_w;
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
    } else {
      bool two_samples = disoccluded;
      mine.M = 1.0;
      float mine_target = 0.0;
      DiReservoir extra = EmptyDiReservoir();
      float extra_target = 0.0;
      if (has_lamps) {
        if ((flags & kFlagNoGlossyRis) == 0 && try_temporal && glossy_or_metal && fast_moving) two_samples = true;
        const uint base_cand = max(di_candidates, 1u);
        const uint n_cand = two_samples ? base_cand * 2u : base_cand;
        const bool all_in_cell =
            count <= n_cand || (two_samples && count <= 64u) ||
            (glossy_or_metal && (flags & kFlagNoGlossyRis) == 0 && count <= 24u);
        const uint iters = all_in_cell ? count : n_cand;
        const float inv_pdf = all_in_cell ? 1.0 : float(count) / float(n_cand);
        if (two_samples) extra.M = 1.0;
        [loop] for (uint k = 0; k < iters; ++k) {
          const uint idx = all_in_cell ? k : min(uint(Random(state) * float(count)), count - 1u);
          const uint lamp_i = LampOfCell(entries, first, idx);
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

        // Second independent RIS reservoir when subsampling (!all_in_cell) on disoccluded / fast-moving pixels.
        if (two_samples && !all_in_cell) {
          [loop] for (uint k = 0; k < iters; ++k) {
            const uint idx = min(uint(Random(state) * float(count)), count - 1u);
            const uint lamp_i = LampOfCell(entries, first, idx);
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

      // Unbiased ReSTIR DI visibility reuse (Bitterli et al. 2020, Alg. 4 + Sec. 4.4): each sample pairs a lamp with a
      // 12-bit deterministic bulb-disc point so V(X)^2 = V(X) (no soft-shadow penumbra darkening across frames). Test
      // the current-frame candidate BEFORE temporal combine so occluded lamps never pollute temporal history, and
      // test V_q(X) when moved && !took_last so shadow-edge MIS weights stay unbiased.
      bool mine_vis = false;
      float3 mine_diff = 0, mine_spec = 0;
      if (mine.lamp != ~0u && mine.W > 0) {
        state = Hash(state ^ 0x7A3Du);
        mine.seed = (state >> 20) & 0xFFFu;
        float4 rows[7];
        DiRadianceSplit(s, surface, pre, mine.lamp, rows, mine_diff, mine_spec);
        if (any(mine_diff + mine_spec > 0) && LampVisible(rows, surface, dist_p, s, pre, mine.seed)) {
          mine_vis = true;
        } else {
          mine.lamp = ~0u;
          mine.seed = 0u;
          mine.W = 0.0;
          mine_target = 0.0;
        }
      }

      bool took_last = false;
      if (got_prev && last.M > 0) {
        if (last.lamp != ~0u && (flags & kFlagRemap) != 0)
          last.lamp = last.lamp < prev_lamp_count ? LampRemap.Load(last.lamp * 4) : ~0u;
        if (last.lamp >= lamp_count) {
          last.lamp = ~0u;
          last.seed = 0u;
          last.W = 0;
        }
        last.M = min(last.M, (fast_moving && glossy_or_metal) ? min(di_m_cap, 4.0) : di_m_cap);
        DiReservoir comb = EmptyDiReservoir();
        const float w_mine = mine_target * mine.W * mine.M;
        comb.w_sum = w_mine;
        comb.M = mine.M;
        if (w_mine > 0) {
          comb.lamp = mine.lamp;
          comb.seed = mine.seed;
        }
        const float t_last = last.lamp != ~0u ? DiTarget(s, surface, pre, last.lamp) : 0.0;
        const float w_last = t_last * last.W * last.M;
        comb.w_sum += w_last;
        comb.M += last.M;
        if (w_last > 0 && Random(state) * comb.w_sum < w_last) {
          comb.lamp = last.lamp;
          comb.seed = last.seed;
          took_last = true;
        }
        if (comb.lamp != ~0u) {
          const float target = took_last ? t_last : mine_target;
          if (moved) {
            GameSurface s_q;
            float3 surface_q;
            DirectSurfaceAt(q_pixel, s_q, surface_q);
            float ps = DiTarget(s_q, surface_q, pre, comb.lamp);
            // Unbiased visibility MIS for shifted temporal reuse: when comb kept mine (!took_last), neighbor q could
            // only have generated (comb.lamp, comb.seed) if that exact bulb sample is visible from q.
            if (!took_last && ps > 0) {
              float4 q_rows[7];
              LampToRows(comb.lamp, q_rows);
              if (!LampVisible(q_rows, surface_q, length(surface_q - eye), s_q, pre, comb.seed)) ps = 0.0;
            }
            const float pi = took_last ? ps : target;
            const float pi_sum = target * mine.M + ps * last.M;
            const float w = target > 0 && pi_sum > 0 ? (comb.w_sum / target) * (pi / pi_sum) : 0.0;
            comb.W = isfinite(w) ? w : 0.0;
          } else {
            const float w = target > 0 && comb.M > 0 ? (comb.w_sum / target) / comb.M : 0.0;
            comb.W = isfinite(w) ? w : 0.0;
          }
        }
        mine = comb;
      }

      // Shade mine (reusing mine_vis / mine_diff / mine_spec with zero extra ray when comb kept mine).
      float3 comb_diff = 0, comb_spec = 0;
      if (mine.lamp != ~0u && mine.W > 0) {
        if (mine_vis && !took_last) {
          comb_diff = mine_diff * mine.W;
          comb_spec = mine_spec * mine.W;
        } else {
          float4 rows[7];
          float3 d_l, s_l;
          DiRadianceSplit(s, surface, pre, mine.lamp, rows, d_l, s_l);
          if (any(d_l + s_l > 0) && LampVisible(rows, surface, dist_p, s, pre, mine.seed)) {
            comb_diff = d_l * mine.W;
            comb_spec = s_l * mine.W;
          } else {
            // Newly occluded (dynamic caster moved in front or permuted neighbor crossed a shadow edge): purge now.
            mine.lamp = ~0u;
            mine.seed = 0u;
            mine.W = 0.0;
          }
        }
      }

      if (two_samples) {
        float3 ex_diff = 0, ex_spec = 0;
        if (extra.lamp != ~0u && extra.W > 0) {
          state = Hash(state ^ 0x9E37u);
          extra.seed = (state >> 20) & 0xFFFu;
          float4 rows[7];
          float3 d_e, s_e;
          DiRadianceSplit(s, surface, pre, extra.lamp, rows, d_e, s_e);
          if (any(d_e + s_e > 0) && LampVisible(rows, surface, dist_p, s, pre, extra.seed)) {
            ex_diff = d_e * extra.W;
            ex_spec = s_e * extra.W;
          } else {
            extra.lamp = ~0u;
            extra.seed = 0u;
            extra.W = 0.0;
            extra_target = 0.0;
          }
        }
        total_diffuse += 0.5 * (comb_diff + ex_diff);
        total_light += 0.5 * (comb_diff + comb_spec + ex_diff + ex_spec);

        if (disoccluded) {
          // Merge the two visibility-tested independent disocclusion reservoirs (M = 2) for next frame's history.
          DiReservoir comb = EmptyDiReservoir();
          const float w1 = mine_target * mine.W;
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
            const float target = took_extra ? extra_target : mine_target;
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
  StoreHistoryEntry(write_base + at * kHistoryEntryBytes, mine, dist_p, s.n, s.model);

  // --- Sun direct light (1 soft-disc shadow ray; 4 stratified rays on fast-moving/disoccluded pixels) ---
  if ((flags & kFlagHasSun) != 0 && any(sun_rows[2].xyz > 0)) {
    const float sun_vis = SunVisibility(pixel, surface, dist_p, s, fast_moving ? 4u : 1u);
    if (sun_vis > 0) {
      float3 sun_diff, sun_spec;
      GameSunRadiance(s, sun_rows, 1.0, sun_diff, sun_spec);
      total_diffuse += sun_vis * sun_diff;
      total_light += sun_vis * (sun_diff + sun_spec);
    }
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

// Updates PrevView at State[0..127] and flips history parity for the next frame.
[numthreads(1, 1, 1)] void DirectLightFinish(uint3 id : SV_DispatchThreadID) {
  if (id.x != 0 || id.y != 0) return;
  const bool worked = Fit.Load(0) == 0;
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint parity = State.Load(96) & 1u;
  [unroll] for (uint r = 0; r < 4; ++r)
    State.Store4(r * 16, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + r]));
  State.Store3(64, asuint(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz));
  State.Store3(80, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz));
  State.Store4(96, uint4(worked ? (parity ^ 1u) : parity, worked ? 1u : 0u, rect.x | (rect.y << 16), 0u));
}
