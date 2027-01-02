// Sample daylight through small openings on rough surfaces. Included by path_indirect.hlsl.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_DAYLIGHT_SAMPLING_HLSLI
#define FF7RT_DAYLIGHT_SAMPLING_HLSLI

#include "lighting/octahedron.hlsli"

// Each cell remembers up to four directions to bright surfaces from the preceding frame.
// Separate azimuth sectors keep a bright patch from taking every slot. Opposite sectors
// compete for the same slot. The high bits only rank candidates for the atomic maximum.
// Neither radiance nor a visibility result is carried into another pixel or frame.
uint DaylightSector(float3 d) {
  if (all(d.xy == 0)) return 0;
  return uint(8.5 + atan2(d.y, d.x) * (4.0 / kPi)) & 3u;
}

uint DaylightHint(float3 d, float level) {
  const uint2 oct = uint2(saturate(OctFromDirection(d) * 0.5 + 0.5) * 1023.0 + 0.5);
  const uint rank = f32tof16(min(level, 60000.0)) >> 3;
  return (rank << 20) | (oct.x << 10) | oct.y;
}

void RecordDaylight(uint at, float3 d, float distance, float3 radiance) {
  const float level = Luminance(radiance) * pre_exposure;
  if (distance > 150 && level > 2 && !g_first_dynamic)
    State.InterlockedMax(at + 16 + DaylightSector(d) * 4, DaylightHint(d, level));
}

// Keep the original diffuse/GGX draw half the time. Otherwise draw uniformly in
// one spherical cap, chosen uniformly among those entirely above the shading plane.
// Evaluate the density of ALL caps containing the final direction, including on draws
// from the original distribution. Return its multiplier and the added density, per sr.
// The surface's fold across the geometric plane comes after both weights are known.
float2 SampleDaylight(SurfaceRays s, uint4 hints, uint seed, inout float3 l) {
  const float extent = 0.01;  // 1 - cos(half angle), about 8 degrees
  float3 axis[4];
  bool valid[4];
  uint count = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const uint2 oct = uint2(hints[i] >> 10, hints[i]) & 1023u;
    axis[i] = DirectionFromOct(float2(oct) * (2.0 / 1023.0) - 1.0);
    valid[i] = hints[i] != 0 && dot(s.normal, axis[i]) > sqrt(extent * (2 - extent)) + 0.001;
    if (valid[i]) ++count;
  }
  if (count == 0) return float2(1, 0);

  const uint roll = Hash(seed ^ 0x7bac3625u);
  if (roll & 1u) {
    const uint pick = min(uint(float(roll >> 8) * (1.0 / 16777216.0) * count), count - 1u);
    float3 centre = 0;
    uint rank = 0;
    [unroll] for (uint j = 0; j < 4; ++j) {
      if (valid[j] && rank == pick) centre = axis[j];
      if (valid[j]) ++rank;
    }
    const uint h = Hash(roll);
    const float2 u = UnitPoint(uint2(h, Hash(h)));
    const float z = 1 - extent * u.x, phi = u.y * (2 * kPi);
    float3 a, b;
    Basis(centre, a, b);
    const float3 d = z * centre + sqrt(max(0.0, 1 - z * z)) * (cos(phi) * a + sin(phi) * b);
    l = float3(dot(s.tangent, d), dot(s.bitangent, d), dot(s.normal, d));
  }
  const float3 direction = normalize(l.x * s.tangent + l.y * s.bitangent + l.z * s.normal);
  uint covers = 0;
  [unroll] for (uint k = 0; k < 4; ++k)
    if (valid[k] && dot(axis[k], direction) >= 1 - extent) ++covers;
  return float2(0.5, (0.5 * covers) / (count * (2 * kPi * extent)));
}

#endif
