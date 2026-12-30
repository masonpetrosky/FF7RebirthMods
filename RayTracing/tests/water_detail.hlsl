// A synthetic inline SSR blend for water_patch, with two inputs and no
// game shaders. The compute shader uses the actual hit projection.
// SPDX-License-Identifier: MIT
#include "water_projection.hlsli"

Texture2D<float4> TranslucentBasePass_SceneColorCopyTexture : register(t0);
Texture2D<float4> TranslucentBasePass_SceneTextures_SceneDepthTexture : register(t1);
RWByteAddressBuffer Reflected : register(u0);

float4 Shade(float4 pos : SV_Position) : SV_Target0 {
  const float4 colour = TranslucentBasePass_SceneColorCopyTexture.Load(int3(pos.xy, 0));
  const float d = TranslucentBasePass_SceneTextures_SceneDepthTexture.Load(int3(pos.xy, 0)).x;
  const float alpha = saturate(colour.w);
  float3 sky = max(1e-9, d.xxx * float3(2, 3, 4));
  return float4(exp2(lerp(log2(sky), log2(max(1e-9, colour.xyz)), alpha)), d);
}

// A padded buffer, different source and receiver, an inset view, non-square
// pixels and a wide range of exposure. Half the pixels read untrusted hits.
[numthreads(8, 8, 1)]
void Cast(uint3 id : SV_DispatchThreadID) {
  if (all(id.xy == 0)) Reflected.Store3(0, uint3(263, asuint(4.0), 0));
  const uint off = 16 + (id.y * 263 + id.x) * 16;
  const uint test = id.y % 8;
  const float2 uv = (float2(255 - id.x, 63 - id.y) + .5) / float2(256, 64);
  float4 clip = float4(uv * float2(2, -2) + float2(-1, 1), 1.0 / 1024.0, 1);
  if (test == 1) clip.x = -1.05;
  if (test == 2) clip.w = -1;
  if (test == 3) clip.z *= .5;
  if (test == 4) clip.z *= 2;
  if (test == 5) clip.z *= 1 + 6.0 / 1024;
  float z;
  // Case 7 checks the ray-only control and a subpixel footprint spanning two depth discontinuities.
  const float strength = test == 7 && id.x < 128 ? 0 : test == 6 ? 52 : 63;
  if (test == 7 && id.x >= 128) clip.xy += float2(0.5 / 256, -1.0 / 64);
  const uint2 at = WaterProjection(clip * 32, uint2(5, 3), uint2(256, 64), strength, true, z);
  const uint lo = f32tof16(0.25) | (f32tof16(0.5) << 16);
  const uint hi = f32tof16(1.5) | (f32tof16(z) << 16);
  const uint status = id.x < 128 ? 0 : f32tof16(-1.0) << 16;
  Reflected.Store4(off, test == 0 ? uint4(0, status, 0, 0) : uint4(lo, hi, at));
}
