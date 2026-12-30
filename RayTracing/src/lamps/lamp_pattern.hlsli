// Angular emission for the chosen lamp. The grid proposes lamps by their
// untinted power. Multiplying the final contribution keeps those probabilities
// valid and avoids a texture lookup for every candidate.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_LAMP_PATTERN_HLSLI
#define FF7RT_LAMP_PATTERN_HLSLI
#include "lamps/lamp_pattern.h"

float2 LampImageUv(float3 d, float3 t, float3 l) {
  const float3 pd = -l;
  const float vx = dot(pd, d), vy = -dot(pd, t), vz = -dot(pd, cross(t, d));
  const float phi = (abs(vx) + abs(vy) > 0) ? atan2(vy, vx) : 0.0;
  return float2(frac(phi * 0.159154937 + 1.0), asin(clamp(vz, -1.0, 1.0)) * 0.318309886 + 0.5);
}

float3 PatternPixel(uint at, uint x, uint y) {
  const uint2 bits = Masks.Load2(at + 32 + 8 * (y * FF7RT_PATTERN_EDGE + x));
  return f16tof32(uint3(bits.x, bits.x >> 16, bits.y));
}

float3 AngularEmission(uint key, float3 l) {
  if ((key & FF7RT_PATTERN_BIT) == 0) return 1;
  const uint slot = key & (FF7RT_PATTERN_SLOTS - 1);
  const uint at = alpha_mask_slots * kAlphaSlotBytes + slot * FF7RT_PATTERN_BYTES;
  const uint4 info = Masks.Load4(at);
  if (info.w != key) return 1;
  const float2 uv = LampImageUv(asfloat(info.xyz), asfloat(Masks.Load3(at + 16)), l);
  const float2 p = uv * FF7RT_PATTERN_EDGE - 0.5;
  const uint last = FF7RT_PATTERN_EDGE - 1;
  const uint x = uint(int(floor(p.x))) & last, next = (x + 1) & last;
  const float y = clamp(p.y, 0.0, float(last));
  const uint lo = uint(y), hi = min(lo + 1, last);
  const float3 top = lerp(PatternPixel(at, x, lo), PatternPixel(at, next, lo), frac(p.x));
  const float3 bottom = lerp(PatternPixel(at, x, hi), PatternPixel(at, next, hi), frac(p.x));
  return lerp(top, bottom, frac(y));
}
#endif
