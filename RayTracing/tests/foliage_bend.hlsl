// One row per placement. The same material order, UVs and primitive numbers in every pose.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Rest : register(t0);  // float3 and one deformation index per corner
ByteAddressBuffer Animation : register(t1);
ByteAddressBuffer Weights : register(t2);
RWByteAddressBuffer Soup : register(u0);
cbuffer Params : register(b0) {
  uint corners;
  uint bytes;
  uint frames;
  uint stride;
  float phase;
  float strength;
};

#include "foliage_wind.hlsli"

[numthreads(64, 1, 1)]
void Main(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= corners) return;
  uint4 entry = Rest.Load4(thread.x * 16);
  float3 p = asfloat(entry.xyz);
  if (entry.w != 0xffffffff) {
    float weight = asfloat(Weights.Load(thread.y * 4)) * strength;
    p += weight * Wind(entry.w, 0, frames, stride, phase);
  }
  Soup.Store3((thread.y * corners + thread.x) * 12, asuint(p));
}
