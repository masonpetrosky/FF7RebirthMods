// What the bounce cache answers the rays that meet a room's walls, for tests/shot_lights.hpp: points at random on the six
// sides of a cube round the world's origin, each asked as a pixel's ray asks (its cell claimed, and kept).
// SPDX-License-Identifier: MIT

#include "indirect/probes_common.hlsli"

// samples_pitch: half the cube's side in cm, and kFront: the points before the origin alone (x over 0).
// WorkBuf: float4 a point: the light's luminance (nits), 1 where the cell held any, the point's x, 0.
static const uint kFront = 0x80000000u;

[numthreads(64, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  uint state = Hash(id * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0xA5C1u));
  const float half_side = float(samples_pitch & ~kFront);
  const uint axis = id % 3;
  float3 at = (2 * float3(Random(state), Random(state), Random(state)) - 1) * half_side, normal = 0;
  const float side = (id / 3) % 2 == 0 ? 1 : -1;
  at[axis] = side * half_side;
  normal[axis] = -side;
  if ((samples_pitch & kFront) != 0 && at.x < 0) {
    at.x = -at.x;
    normal.x = -normal.x;
  }
  float3 light, emissive;
  const bool lit = BounceLight(at + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, normal, state, light, emissive);
  WorkBuf.Store4(id * 16, asuint(float4(lit ? Luminance(light) : 0, lit, at.x, 0)));
}
