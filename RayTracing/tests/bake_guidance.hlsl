// SPDX-License-Identifier: MIT
#include "bake_guidance.hlsli"
#include "sobol.hlsli"

RWStructuredBuffer<float4> Output : register(u0);

[numthreads(64, 1, 1)]
void Main(uint3 id : SV_DispatchThreadID) {
  const uint stride = 13;
  uint i = id.x;
  bool path = (i & 1) != 0;
  float exposure = exp2(float((i >> 1) & 15) - 8);
  float ratio = float(i >> 5) / 8.0;
  float4 bake = float4(float3(0.5, 1, 2) * exposure, 1);
  float3 traced = bake.rgb * ratio;
  float4 value = DiffuseOutput(bake, traced, true, path);
  Output[i * stride] = value;
  Output[i * stride + 1] = DiffuseOutput(value, traced * 100, true, path);
  Output[i * stride + 2] = DiffuseOutput(float4(0, 0, 0, 1), traced, true, path);
  Output[i * stride + 3] = DiffuseOutput(float4(bake.rgb, 0), traced, true, path);
  Output[i * stride + 4] = DiffuseOutput(bake, traced, false, path);
  float roughness = float(i >> 5) / 255;
  float share = ReflectionShare(roughness, path ? 1 : 0);
  float sky = float((i >> 1) & 15) / 15;
  Output[i * stride + 5] = ReflectionOutput(float3(1, 2, 4) * (1.0 - sky), sky, share);
  Output[i * stride + 6] = DiffuseOutput(bake, float3(0, 0, ratio * 4) * exposure, true, path);
  Output[i * stride + 7] = DiffuseOutput(bake, float3(0, asfloat(0x7fc00000), 0), true, path);
  Output[i * stride + 8] = DiffuseOutput(bake, traced, true, path, BakeTest(17, uint2(64 * i, 0)));
  const float guided = MetalRayShare(share, roughness, path ? 1 : 0);
  Output[i * stride + 9] = ReflectionOutput(float3(1, 2, 4) * (1.0 - sky), sky, guided);
  Output[i * stride + 10] = ReflectionOutput(0, sky * 2.0, guided);
  Output[i * stride + 11] = DiffuseOutput(bake, traced, true, path, 0, true);

  // Check every direction number and mixed indices against the original loop.
  uint index = i < 32 ? 1u << (i & 31u) : i * 0x9e3779b9u;
  uint reference = 0;
  [loop] for (uint bit = 1u, v = 0x80000000u; bit != 0; bit <<= 1, v ^= v >> 1) {
    if ((index & bit) != 0) reference ^= v;
  }
  Output[i * stride + 12] = SobolSecond(index) == reference ? 1.0 : 0.0;
}
