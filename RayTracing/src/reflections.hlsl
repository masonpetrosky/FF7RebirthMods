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

#endif
