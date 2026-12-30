// Stage 5's passes (docs/plan.md, stage 5), at SampleGI's dispatch right after it:
//   Marker (step 1): B as SampleGI wrote it, marked where it is valid.
//   Level (LEVEL=1): the words that every later pass of ours reads: the sky (gi_light.hlsli, SkyShare; sky.hpp says
//          how bright, and how its light lies), the mist's.
// SPDX-License-Identifier: MIT

#if LEVEL

#include "atmosphere/mist.h"
#include "atmosphere/sky_level.hlsli"

RWByteAddressBuffer SkyLevel : register(u0);  // sky_level.hlsli's words
cbuffer LevelConstants : register(b0) {
  float3 sky;     // nits
  uint mist;      // (mist.h, kMistAt)
  float3 spread;  // (sky.hpp, SkySpread)
};

[numthreads(1, 1, 1)] void Level() {
  SkyLevel.Store4(0, uint4(asuint(sky), 1u));
  SkyLevel.Store3(16, asuint(spread));
  SkyLevel.Store(kMistAt, mist);
}

#else

RWTexture2D<float4> EnvironmentIrradianceB : register(u0);

// The first check in game: B as SampleGI wrote it, marked where it is valid, so the composite takes the bake's light as
// SampleGI evaluates it without the composite's AO, multi-bounce factor and steering toward its own probe terms.
[numthreads(8, 8, 1)] void Marker(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  EnvironmentIrradianceB.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  float4 b = EnvironmentIrradianceB[id.xy];
  if (b.a == 0) return;
  b.a = 2;
  EnvironmentIrradianceB[id.xy] = b;
}

#endif
