// Directions on the octahedron's square, as the probes' maps hold them.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_OCTAHEDRON_HLSLI
#define FF7RT_OCTAHEDRON_HLSLI

// On [-1, 1]^2.
float2 OctFromDirection(float3 d) {
  d /= abs(d.x) + abs(d.y) + abs(d.z);
  float2 e = d.xy;
  if (d.z < 0) e = (1 - abs(d.yx)) * float2(d.x >= 0 ? 1 : -1, d.y >= 0 ? 1 : -1);
  return e;
}

float3 DirectionFromOct(float2 e) {
  float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
  const float t = saturate(-n.z);
  n.x += n.x >= 0 ? -t : t;
  n.y += n.y >= 0 ? -t : t;
  return normalize(n);
}

// The direction of a texel inside a map of `inside` texels a side (x, y from 0).
float3 TexelDirection(uint2 texel, uint inside) { return DirectionFromOct((float2(texel) + 0.5) / inside * 2 - 1); }

#endif
