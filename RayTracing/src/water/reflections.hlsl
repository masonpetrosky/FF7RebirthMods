// Stage 6's reflections (docs/plan.md, stage 6, "Our reflections, offline"), on the probes' root signature (the
// cascades for the light past the traced hits). The composite multiplies its own specular factor after R (the split
// sum's mean reflectance of F0, its fit, its multiple-scattering compensation), so these give R, the reflection lobe's
// pre-filtered radiance: its light weighted as the BRDF weighs it, normalized.
//   Trace (REFLECT_TRACE; REFLECT_HITS 1 or 2): a ray a pixel from the GGX lobe's visible normals (path_trace.hlsli:
//       the roughness the composite shades with, alpha its square), its light as the screen probes' rays take it
//       (probes_common.hlsli's GatherRay: REFLECT_HITS traced hits, then the cascades' irradiance; a miss the sky),
//       weighted w = F G2 / G1 (the visible-normal sample's BRDF x cos / pdf, F0 ReflectF0's): a direction below the
//       shading surface w 0, below the geometric one w counted and its light 0 (occluded). R is sum(w L) / sum(w) over
//       the frames. The tests' form (ACCUMULATE) adds float4(w L, w) into Out a pixel of the view rect.
//   Along (REFLECT_ALONG): the cascades' irradiance at the pixel toward the lobe's dominant direction (the normal and
//       the mirror direction blended by the roughness, Unreal's GetSpecularDominantDir; the cascades hold it over pi),
//       no ray: what a wide lobe sees, for rough surfaces. The tests' form adds float4(it, 1).
// The frame (rays_and_frame's high 16 bits) picks each pixel's random numbers. The passes at a rate by roughness, their
// history, their filter and the game form are the last section's (Begin, Classify, ListRays, Accumulate, Filter,
// Remember).
// SPDX-License-Identifier: MIT

#include "indirect/probes_common.hlsli"
#include "indirect/path_trace.hlsli"
#include "capture/capture_tests.hlsli"
#include "water/glossy.hlsli"

#ifndef REFLECT_HITS
#define REFLECT_HITS 1
#endif

// The surface at a pixel of the view rect, as the composite shades it: false at the sky.
bool ReflectSurface(uint2 offset, out SurfaceRays s, out float roughness, out float3 v, out float nov) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  roughness = 1;
  v = 0;
  nov = 1;
  if (!(device_z > 0)) {
    s = (SurfaceRays)0;
    return false;
  }
  s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 b = GBufferB.Load(int3(pixel, 0));
  roughness = GameRoughness(b.b, uint(round(saturate(b.a) * 255)) & 15u);
  v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  nov = max(1e-5, abs(dot(s.normal, v)));
  return true;
}

// F0's luminance at a pixel for the samples' Fresnel weights: the dielectric's from G-buffer A's alpha, a metal's taken
// as 0.7 (its F0 is its base colour, in G-buffer C, which the probes' root signature does not bind; F hardly varies
// over a metal's lobe, so the weights barely depend on it). Outputs the shading model (G-buffer B's low 4 alpha bits).
float ReflectF0(uint2 offset, out uint model) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float4 a = GBufferA.Load(int3(pixel, 0)), b = GBufferB.Load(int3(pixel, 0));
  model = uint(round(saturate(b.a) * 255)) & 15u;
  return GameF0(a.a, b.r, model, 0.7).x;
}

float ReflectF0(uint2 offset) {
  uint model;
  return ReflectF0(offset, model);
}

// Firefly-safe cap on learned emissive fixtures in reflections (linear absolute nits). Scales inversely with GGX lobe
// solid angle (alpha^2 = r^4) so mirror/glossy floors (r <= 0.15) keep crisp 100-250 nit bulb/neon reflections while
// medium-rough surfaces (r >= 0.30) stay firefly-free under 1-spp DLSS-RR. Hair (kGameHair) is excluded (thin strands
// ring dark under DLSS-RR), and moving characters (weak temporal history, 100 cm reach) keep a modest cap.
float ReflectEmissiveCap(float alpha, uint model, bool is_char) {
  if ((rays_and_frame & 0x80u) == 0 || model == kGameHair) return 0;
  const uint k_code = (rays_and_frame >> 8) & 0x3Fu;
  if (k_code == 63u) return 1e6;
  const float scale = (k_code > 0 ? float(k_code) : 16.0) * (1.0 / 16.0);
  const float cap = min(300.0 * scale, (0.16 * scale) / (alpha * alpha + 0.0003));
  return is_char ? min(cap, 6.0 * scale) : cap;
}

// The characters' and props' glossy and metal parts' form (reflections.hpp, Settings: glossy_form; rays_and_frame bits
// 14-15): 0 by their own motion (build 57, ReflectRrChar), 1 build 55's (the reach), 2 build 56's (all the way), 3 the
// debug view of their motion.
uint GlossyForm() { return (rays_and_frame >> 14) & 3u; }
// A character's or prop's ray's reach (reflections.hpp, Settings: character_reach): 0 (all the way) on their glossy and
// metal parts unless glossy_form 1 asks for build 55's form (form 0 blends by motion in ReflectRrChar); 25 cm x
// 2^(code - 1) on the rest, the cascades' light past it.
float CharacterReach(uint reach_code, bool glossy) {
  if (reach_code == 0 || (glossy && GlossyForm() != 1)) return 0;
  return 25.0 * float(1u << (reach_code - 1));
}

void AddReflection(uint2 offset, float4 value) {
#if ACCUMULATE
  const uint at = (offset.y * out_pitch + offset.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + value));
#endif
}

// The cascades' light a glossy lobe takes without a ray: their irradiance (over pi) at the surface toward the lobe's
// dominant direction, the normal and the mirror direction blended by the roughness (Unreal's GetSpecularDominantDir;
// `alpha` the roughness squared). Along's, and what a character's glossy part takes while it moves (build 55's form).
float3 LobeFarField(SurfaceRays s, float3 v, float alpha) {
  const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
  const float3 dominant = normalize(lerp(s.normal, mirror, (1 - alpha) * (sqrt(1 - alpha) + alpha)));
  float3 irradiance = 0;
  ProbesIrradiance(s.over - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, dominant, v, s.geometric, irradiance);
  return irradiance;
}

#if REFLECT_TRACE

[numthreads(8, 8, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  // The roughness cutoff (samples_pitch's float bits; 0 none): rougher pixels left to another way.
  if (samples_pitch != 0 && roughness >= asfloat(samples_pitch)) return;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(float3(dot(v, s.tangent), dot(v, s.bitangent), nov), alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  if (nol > 0) {
    // Weighted by the sample's Fresnel too (its F0's luminance): the composite multiplies R by its split sum's mean
    // reflectance, so R must be the lobe's light weighted as F weighs it. Unweighted, a rough dielectric's grazing
    // directions (F near 1) count as little as the rest (F 0.04), and on Kalm R came out 20% bright.
    value.w = GgxSampleWeight(ReflectF0(id.xy), alpha, nov, nol, voh).x;
    if (dot(l, s.geometric) > 0)
      value.rgb = value.w * GatherRay(SafeRayOrigin(s), 0, l, REFLECT_HITS, BounceSky(), state);
  }
  AddReflection(id.xy, value);
}

#elif REFLECT_ALONG

[numthreads(8, 8, 1)] void Along(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  AddReflection(id.xy, float4(LobeFarField(s, v, roughness * roughness), 1));
}

#elif REFLECT_BEGIN || REFLECT_CLASSIFY || REFLECT_RAYS || REFLECT_ACCUMULATE || REFLECT_FILTER || REFLECT_REMEMBER || \
    REFLECT_RR || REFLECT_RR_CHAR || REFLECT_HOLD || REFLECT_RR_OUT

#include "water/reflection_layout.hlsli"
#include "water/reflection_history.hlsli"
#include "water/reflection_rays.hlsli"

#if REFLECT_BEGIN

[numthreads(1, 1, 1)] void Begin() {
  WorkBuf.Store4(kCountAt, uint4(0, ProbesWork() ? 1 : 0, 0, 0));
  [unroll] for (uint i = 0; i < 8; ++i) WorkBuf.Store4(kMotionAt + i * 16, uint4(0, 0, 0, 0));
  WorkBuf.Store4(kMotionAt + 128, uint4(0, 0, 0, 0x10000u | (rays_and_frame >> 16)));
}

#elif REFLECT_CLASSIFY

// The last frames' history at the surface point `world` (world, cm; its shading normal `n`, `v` toward the camera,
// `roughness` the composite's; `offset` its pixel, `distance` its distance from the camera): the history written last,
// at its four pixels round where the last view saw the point (the game's motion vectors where they say it moved, else
// the last view's own projection of it) that agree with it (HistoryAgrees), bilinear over the sums (R w, the sky's share
// w and w: a pixel without weight lends no R), the rays bilinear; w and the rays then times what the view direction's
// turn since leaves of the reflection lobe's width. False where no pixel agrees.
bool ReflectHistory(float3 world, float3 n, float3 v, float roughness, uint2 offset, float distance,
                    out History out_h) {
  out_h = (History)0;
  float2 f;
  float expected;
  uint parity;
  if (Fresh() || !LastViewPixel(kPrevAt, world, f, expected, parity)) return false;
  float2 moved;
  if (LastPixelByMotion(offset, moved)) {  // a moving object: where its surface was, at about the distance it is now
    f = moved;
    expected = distance;
  }
  const uint2 rect = RectSize();
  const int2 base = int2(floor(f));
  const float2 a = f - float2(base);
  const uint read_at = HistoryAt(parity);
  float3 sum = 0, plain = 0;
  float sky_sum = 0, plain_sky = 0, w = 0, rays = 0, weights = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(i & 1, i >> 1);
    const int2 q = base + corner;
    if (any(q < 0) || any(q >= int2(rect))) continue;
    const History g = UnpackHistory(WorkBuf.Load4(read_at + (q.y * rect.x + q.x) * 16));
    if (!HistoryAgrees(g.distance, expected, g.n, n)) continue;
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    const float b = bilinear.x * bilinear.y;
    sum += b * g.w * g.r;
    plain += b * g.r;
    sky_sum += b * g.w * g.sky;
    plain_sky += b * g.sky;
    w += b * g.w;
    rays += b * g.rays;
    weights += b;
  }
  if (!(weights > 0.05)) return false;
  out_h.r = w > 0 ? sum / w : plain / weights;
  out_h.sky = w > 0 ? sky_sum / w : plain_sky / weights;
  // The view direction's turn at the point since the last view (the camera's move: its turn alone changes none), against
  // the lobe's width: twice the half-angle holding 75% of GGX's normals (atan(3 alpha): Frostbite's course notes, NRD's
  // GetSpecularLobeHalfAngle), the reflected directions spreading twice as far as the normals.
  const float3 last_camera = asfloat(WorkBuf.Load3(kPrevAt + 80));
  const float3 last_v = normalize(last_camera - (world + asfloat(WorkBuf.Load3(kPrevAt + 64))));
  const float turned = 2 * asin(saturate(0.5 * length(last_v - v)));
  const float alpha = roughness * roughness;
  const float keep = saturate(1 - turned / max(2 * atan(3 * alpha), 1e-4));
  out_h.w = w / weights * keep;
  out_h.rays = rays / weights * keep;
  return true;
}

[numthreads(8, 8, 1)] void Classify(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  bool traces = false;
  if (all(id.xy < rect) && Worked()) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint write_at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
    const float device_z = Depth.Load(int3(pixel, 0));
    if (!(device_z > 0)) {
      WorkBuf.Store4(write_at, uint4(0, 0, f32tof16(-1.0), 0));  // the sky
    } else {
      const float3 surface = SurfaceAt(int2(pixel), device_z);
      const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
      const float distance = length(to_camera);
      const float3 v = to_camera / max(distance, 1e-3);
      const float4 b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(b.a) * 255)) & 15u;
      const float roughness = GameRoughness(b.b, model);
      const float3 n = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), v);  // as SurfaceRaysAt's
      History h;
      const bool kept = ReflectHistory(surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, n, v, roughness, id.xy,
                                       distance, h);
      const uint frames = (samples_pitch >> (roughness >= kReflectCutoff ? 16 : 8)) & 0xFFu;
      const float decay = frames > 0 ? 1 - 1.0 / frames : 0;
      h.w *= decay;
      h.rays *= decay;
      traces = !kept || h.rays < kYoungRays || ReflectTraces(id.xy, roughness);
      h.traced = traces;
      h.distance = distance;
      h.roughness = roughness;
      h.n = n;
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xC1A5u)));
      WorkBuf.Store4(write_at, PackHistory(h, state));
    }
  }
  // Appended a wave at a time: one atomic a wave.
  const uint lanes = WaveActiveCountBits(traces), before = WavePrefixCountBits(traces);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) WorkBuf.InterlockedAdd(kCountAt, lanes, base);
  base = WaveReadLaneFirst(base);
  if (traces) WorkBuf.Store(kListAt + (base + before) * 4, id.x | (id.y << 16));
}

#elif REFLECT_RAYS

// A thread a listed pixel, the groups in rows of kRayGroupsWide (src/water/reflections.cpp: a dispatch takes at most 65535
// groups a side, and 4K's pixels are 129,600 groups of 64).

[numthreads(64, 1, 1)] void ListRays(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  if (i >= min(WorkBuf.Load(kCountAt), ReflectPixels())) return;
  const uint packed = WorkBuf.Load(kListAt + i * 4);
  const uint2 offset = uint2(packed & 0xFFFFu, packed >> 16);
  float hit;
  StoreSample(offset, ReflectRay(offset, hit));
  WorkBuf.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
}

#elif REFLECT_ACCUMULATE

[numthreads(8, 8, 1)] void Accumulate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;
  const uint at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
  History h = UnpackHistory(WorkBuf.Load4(at));
  if (!(h.distance > 0) || !h.traced) return;  // the sky, or no ray this frame
  const uint2 s2 = WorkBuf.Load2(FrameAt() + ReflectIndex(id.xy) * 8);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float w = abs(sample.w), weights = h.w + w;
  if (weights > 0) {
    h.r = (h.r * h.w + sample.rgb) / weights;
    h.sky = (h.sky * h.w + (sample.w < 0 ? w : 0)) / weights;
  }
  h.w = weights;
  h.rays += 1;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xA11Cu)));
  WorkBuf.Store4(at, PackHistory(h, state));
}

#elif REFLECT_FILTER

#include "water/reflection_filter.hlsli"

#elif REFLECT_LIST || REFLECT_RR || REFLECT_RR_CHAR
#include "water/reflection_reconstruction.hlsli"

#elif REFLECT_HOLD
#include "water/reflection_hold.hlsli"

#elif REFLECT_RR_OUT
#include "water/reflection_output.hlsli"

#else  // REFLECT_REMEMBER

[numthreads(1, 1, 1)] void Remember() { RememberView(kPrevAt, Worked()); }

#endif
#endif
