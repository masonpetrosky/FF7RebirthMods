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
// The frame (rays_and_frame's high 16 bits) picks each pixel's random numbers.
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"
#include "path_trace.hlsli"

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
// over a metal's lobe, so the weights barely depend on it).
float ReflectF0(uint2 offset) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float4 a = GBufferA.Load(int3(pixel, 0)), b = GBufferB.Load(int3(pixel, 0));
  return GameF0(a.a, b.r, uint(round(saturate(b.a) * 255)) & 15u, 0.7).x;
}

void AddReflection(uint2 offset, float4 value) {
#if ACCUMULATE
  const uint at = (offset.y * out_pitch + offset.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + value));
#endif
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
      value.rgb = value.w * GatherRay(s.origin, s.bias, l, REFLECT_HITS, asfloat(SkyLevelIn.Load3(0)), state);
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
  const float a = roughness * roughness;
  const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
  const float3 dominant = normalize(lerp(s.normal, mirror, (1 - a) * (sqrt(1 - a) + a)));
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 irradiance = 0;
  ProbesIrradiance(s.surface - pre, dominant, v, s.geometric, irradiance);  // already over pi
  AddReflection(id.xy, float4(irradiance, 1));
}

#elif REFLECT_CLASSIFY || REFLECT_RAYS || REFLECT_ACCUMULATE

// "Reflections at budget" (docs/plan.md, stage 6), B and C: each pixel traces its own ray at a rate by its roughness
// (every frame, every other in a checkerboard, or one frame in four), the pixels that trace this frame packed into a
// list first so the ray pass runs full waves (a thread a 2 x 2 block tracing its pixels due, no list, ran 5-15% slower); each pixel's history keeps the sums of its own rays' w L and w over
// frames (w = F G2 / G1, as Trace's), so its R, their ratio, is the ratio of sums Trace converges to. (Neighbours'
// rays reused, Stachowiak's way, brightened the contact detail: a deck's seams took their planks' light, +18-37% at
// the 90th percentile tile; 2026-11-23.)
// The u9 buffer (ScreenProbes' register; the reflections' own bound there): the list's count (16 bytes), the list
// (a word a traced pixel: x | y << 16), this frame's sample a pixel (half4: w L, w; 0 none), the history a pixel (half4:
// R, the sum of w; R rounded at random, RandomHalf, so a long history keeps its small steps), each over the view
// rect's pixels in rows: 16 + 20 bytes a pixel in all. (As float4s the pass over the sums alone cost 0.23 ms a frame at
// 1080p: its memory.)
// samples_pitch: the rates, the smooth pixels' (bits 0-1), the rough's below kReflectRougher (bits 2-3), the rougher's
// (bits 24-25): 0 every frame, 1 every other in a checkerboard, 2 one frame in four (a 2 x 2 block's pixels in turn), 3
// one in eight (a 2 x 4 block's); one traced hit (else two) for the smooth (bit 4), the rough (bit 5), the rougher
// (bit 6); the history's length in frames, the smooth pixels' (bits 8-15) and the rough's and rougher's (bits 16-23):
// its sums decay by 1 - 1 / it (0: this frame's alone).
static const float kReflectCutoff = 0.4, kReflectRougher = 0.6;

// The roughness the composite shades with at a pixel of the view rect; -1 at the sky.
float ReflectRoughness(uint2 offset) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  if (!(Depth.Load(int3(pixel, 0)) > 0)) return -1;
  const float4 b = GBufferB.Load(int3(pixel, 0));
  return GameRoughness(b.b, uint(round(saturate(b.a) * 255)) & 15u);
}
static const uint kListAt = 16;
uint ReflectPixels() { return uint(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].x) * uint(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].y); }
uint FrameAt() { return kListAt + ReflectPixels() * 4; }
uint HistoryAt() { return FrameAt() + ReflectPixels() * 8; }
uint ReflectIndex(uint2 offset) { return offset.y * uint(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].x) + offset.x; }


// This frame's sample at a pixel, as halves.
void StoreSample(uint2 offset, float4 value) {
  value = all(isfinite(value)) ? min(value, 60000) : 0;
  ScreenProbes.Store2(FrameAt() + ReflectIndex(offset) * 8,
                      uint2(f32tof16(value.r) | (f32tof16(value.g) << 16), f32tof16(value.b) | (f32tof16(value.w) << 16)));
}

// Whether the pixel at `offset` (roughness `roughness`, -1 the sky) traces this frame.
bool ReflectTraces(uint2 offset, float roughness) {
  if (roughness < 0) return false;
  const uint shift = roughness >= kReflectRougher ? 24 : roughness >= kReflectCutoff ? 2 : 0;
  const uint rate = (samples_pitch >> shift) & 3u, frame = rays_and_frame >> 16;
  static const uint kTurn[4] = {0, 3, 1, 2};               // a 2 x 2 block's pixels in turn, the diagonals first
  static const uint kTurn8[8] = {0, 5, 3, 6, 1, 4, 2, 7};  // a 2 x 4 block's, spread
  if (rate == 0) return true;
  if (rate == 1) return ((offset.x + offset.y + frame) & 1) == 0;
  if (rate == 2) return ((offset.x & 1) | ((offset.y & 1) << 1)) == kTurn[frame & 3];
  return ((offset.x & 1) | ((offset.y & 3) << 1)) == kTurn8[frame & 7];
}

// The pixel's ray this frame: float4(w L, w), w = F G2 / G1 (0 below the shading surface; L 0 below the geometric).
float4 ReflectRay(uint2 offset) {
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return 0;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(float3(dot(v, s.tangent), dot(v, s.bitangent), nov), alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  if (nol > 0) {
    value.w = GgxSampleWeight(ReflectF0(offset), alpha, nov, nol, voh).x;
    if (dot(l, s.geometric) > 0) {
      const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
      value.rgb = value.w * GatherRay(s.origin, s.bias, l, hits, asfloat(SkyLevelIn.Load3(0)), state);
    }
  }
  return value;
}

#if REFLECT_CLASSIFY

[numthreads(8, 8, 1)] void Classify(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const bool inside = all(id.xy < rect);
  bool traces = false;
  if (inside) {
    ScreenProbes.Store2(FrameAt() + ReflectIndex(id.xy) * 8, 0);
    traces = ReflectTraces(id.xy, ReflectRoughness(id.xy));
  }
  // Appended a wave at a time: one atomic a wave.
  const uint lanes = WaveActiveCountBits(traces), before = WavePrefixCountBits(traces);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) ScreenProbes.InterlockedAdd(0, lanes, base);
  base = WaveReadLaneFirst(base);
  if (traces) ScreenProbes.Store(kListAt + (base + before) * 4, id.x | (id.y << 16));
}

#elif REFLECT_RAYS

[numthreads(64, 1, 1)] void ListRays(uint3 id : SV_DispatchThreadID) {
  if (id.x >= ScreenProbes.Load(0)) return;
  const uint packed = ScreenProbes.Load(kListAt + id.x * 4);
  const uint2 offset = uint2(packed & 0xFFFFu, packed >> 16);
  StoreSample(offset, ReflectRay(offset));
}

#else  // REFLECT_ACCUMULATE

[numthreads(8, 8, 1)] void Accumulate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (all(id.xy == 0)) ScreenProbes.Store(0, 0);  // the next frame's list counted afresh (ListRays has read it)
  if (any(id.xy >= rect)) return;
  const uint at = ReflectIndex(id.xy) * 8;
  const float roughness = ReflectRoughness(id.xy);
  const uint frames = (samples_pitch >> (roughness >= kReflectCutoff ? 16 : 8)) & 0xFFu;
  const uint2 s2 = ScreenProbes.Load2(FrameAt() + at), h2 = ScreenProbes.Load2(HistoryAt() + at);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float3 last = float3(f16tof32(h2.x), f16tof32(h2.x >> 16), f16tof32(h2.y));
  const float kept = f16tof32(h2.y >> 16) * (frames > 0 ? 1 - 1.0 / frames : 0);
  const float weights = kept + sample.w;
  const float3 r = weights > 0 ? (last * kept + sample.rgb) / weights : 0;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xA11Cu)));
  ScreenProbes.Store2(HistoryAt() + at, uint2(RandomHalf(r.r, state) | (RandomHalf(r.g, state) << 16),
                                              RandomHalf(r.b, state) | (f32tof16(min(weights, 60000)) << 16)));
  AddReflection(id.xy, float4(r * weights, weights));  // the tests' form: the sums, their ratio R
}

#endif
#endif
