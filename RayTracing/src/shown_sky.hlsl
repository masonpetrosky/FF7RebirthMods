// The mean of the sky that the picture shows, in stops, a channel each (shown_sky.cpp): a lattice of pixels, those behind
// which nothing stands.
// SPDX-License-Identifier: MIT

Texture2D<float4> Color : register(t0);
Texture2D<float> Depth : register(t1);
RWByteAddressBuffer Sums : register(u0);  // uint the pixels, then the sum of their stops for red, green and blue
cbuffer Constants : register(b0) {
  uint2 size;
  float pre_exposure;
  uint clear;  // the sums set to 0
};

static const uint2 kLattice = uint2(64, 40);
static const float kLowest = -20, kSteps = 256;  // stops of a nit

[numthreads(8, 8, 1)] void Main(uint3 id : SV_DispatchThreadID) {
  if (clear != 0) {
    if (all(id.xy == 0)) Sums.Store4(0, uint4(0, 0, 0, 0));
    return;
  }
  const uint2 pixel = min(uint2((id.xy + 0.5) * size / kLattice), size - 1);
  if (Depth.Load(int3(pixel, 0)) != 0) return;
  const float3 nits = Color.Load(int3(pixel, 0)).rgb / max(pre_exposure, 1e-9);
  if (!all(isfinite(nits))) return;
  const uint3 stops = uint3((clamp(log2(max(nits, 1e-6)), kLowest, 20) - kLowest) * kSteps);
  uint ignored;
  Sums.InterlockedAdd(0, 1u, ignored);
  Sums.InterlockedAdd(4, stops.r, ignored);
  Sums.InterlockedAdd(8, stops.g, ignored);
  Sums.InterlockedAdd(12, stops.b, ignored);
}
