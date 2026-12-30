// What the game's mist does to light that comes along given rays (src/atmosphere/mist.hlsli), for tests/mist_test.cpp.
// SPDX-License-Identifier: MIT

#include "../src/gpu/view_layout.h"

struct Ray {
  float3 origin;  // translated world, cm
  float t;
  float3 direction;
  float radiance;
};
StructuredBuffer<Ray> Rays : register(t0);
ByteAddressBuffer SkyLevelIn : register(t1);
RWStructuredBuffer<float4> Arrives : register(u0);  // the mean over `tries` rays, and of its luminance's square

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0) {
  uint count, tries;
};

// (surface_rays.hlsli's.)
uint Pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float Random(inout uint state) { return float(Pcg(state) >> 8) * (1.0 / 16777216.0); }

#include "../src/atmosphere/mist.hlsli"

[numthreads(64, 1, 1)] void Look(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = group.x * 64 + lane;
  if (i >= count) return;
  const Ray ray = Rays[i];
  float4 sum = 0;
  uint state = i * 0x9E3779B9u + 12345u;
  Pcg(state);
  [loop] for (uint n = 0; n < tries; ++n) {
    const float3 c = ThroughMist(ray.origin, ray.direction, ray.t, ray.radiance, state);
    const float y = dot(c, float3(0.2126, 0.7152, 0.0722));
    sum += float4(c, y * y);
  }
  Arrives[i] = sum / float(tries);
}
