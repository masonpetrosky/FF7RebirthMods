// The mean of the sky that the picture shows, in stops, a channel each (shown_sky.cpp): a lattice of pixels, those behind
// which nothing stands, each to the part of the sky it lies in (sky_shape.h). And the stops of what a clear sky would
// show there, over its mean.
// SPDX-License-Identifier: MIT

#include "atmosphere/sky_shape.h"

Texture2D<float4> Color : register(t0);
Texture2D<float> Depth : register(t1);
RWByteAddressBuffer Sums : register(u0);  // a part: uint the pixels, the stops' sums: red, green, blue, a clear sky's
cbuffer Constants : register(b0) {
  uint2 size;
  float pre_exposure;
  uint clear;  // the sums set to 0
  float4 across, up, ahead;  // the way of a point (x, y) of the screen is ahead + across x + up y; 0: not known
  float4 to_sun;             // 0: none; w: 1 over the clear sky's mean
};

static const uint2 kLattice = uint2(64, 40);
static const float kLowest = -20, kSteps = 256;  // stops of a nit
static const float kSunDisc = 0.985;             // the cosine of 10 degrees: the glare round the sun is no sky

uint4 Stops(float4 x) {
  return uint4((clamp(log2(max(x, 1e-6)), kLowest, 20) - kLowest) * kSteps);
}

[numthreads(8, 8, 1)] void Main(uint3 id : SV_DispatchThreadID) {
  if (clear != 0) {
    const uint4 all_of_them = uint4(0, 1, 2, 3) + 4 * (8 * id.y + id.x);
    for (int i = 0; i < 4; ++i)
      if (all_of_them[i] < 5 * kSkyParts) Sums.Store(4 * all_of_them[i], 0);
    return;
  }
  const uint2 pixel = min(uint2((id.xy + 0.5) * size / kLattice), size - 1);
  if (Depth.Load(int3(pixel, 0)) != 0) return;
  const float3 nits = Color.Load(int3(pixel, 0)).rgb / max(pre_exposure, 1e-9);
  if (!all(isfinite(nits))) return;
  float clear_sky = 1;
  uint part = 0;
  if (any(ahead.xyz != 0)) {
    const float2 at = (pixel + 0.5) / size * float2(2, -2) + float2(-1, 1);
    const float3 way = normalize(ahead.xyz + across.xyz * at.x + up.xyz * at.y);
    part = SkyPartOf(way.x, way.y, way.z);
    if (any(to_sun.xyz != 0)) {
      const float by_sun = dot(way, to_sun.xyz);
      if (by_sun > kSunDisc) return;
      clear_sky = ClearSkyAt(way.z, by_sun) * to_sun.w;
    }
  }
  const uint4 stops = Stops(float4(nits, clear_sky));
  const uint sums = 20 * part;
  uint ignored;
  Sums.InterlockedAdd(sums, 1u, ignored);
  Sums.InterlockedAdd(sums + 4, stops.r, ignored);
  Sums.InterlockedAdd(sums + 8, stops.g, ignored);
  Sums.InterlockedAdd(sums + 12, stops.b, ignored);
  Sums.InterlockedAdd(sums + 16, stops.a, ignored);
}
