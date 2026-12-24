// How much of the sun and of the artists' ambient light src/probes_common.hlsli finds on what rays meet (SunOnMoving,
// AmbientLeftAt), for tests/sun_on_cast.hpp's points: a hit, and the marks of the pixel its ray began at.
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

StructuredBuffer<float4> Hits : register(t20);      // xyz the point in the translated world; w the pixel's marks / 16
RWStructuredBuffer<float3> Answers : register(u20);  // the sun; the ambient light on a character, and on scenery

[numthreads(1, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  g_pixel_marks = uint(Hits[id].w) * 16;
  const float3 hit = Hits[id].xyz;
  Answers[id] = float3(SunOnMoving(hit), AmbientLeftAt(hit, true), AmbientLeftAt(hit, false));
}
