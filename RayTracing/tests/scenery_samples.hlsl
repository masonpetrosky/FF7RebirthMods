// Run the independent sampler, diagnostic pairing and sun sampling without a scene.
// SPDX-License-Identifier: MIT

#define PATH_INDIRECT_BASE 1
#define PAIRS 1
#define NO_REACH 1
#include "indirect/path_indirect.hlsl"
#include "indirect/hair_visibility.hlsli"

uint SceneryCell(uint2 pixel, uint frame) {
  const uint seed = ScenerySeedAt(pixel, frame, 0u);
  const float2 u = ScenerySample(pixel, frame, seed, Hash(seed), false);
  if (any(u < 0.0) || any(u >= 1.0)) return 255;
  const uint2 cell = uint2(u * 3.0);
  return cell.x + 3u * cell.y;
}

// Two coincident caps, a disjoint cap and a rejected direction below the horizon.
// Compare the integral and first moment of a unit diffuse lobe with known values.
float2 DaylightTrial(uint2 id, uint frame) {
  SurfaceRays s = (SurfaceRays)0;
  s.normal = float3(0, 0, 1);
  s.tangent = float3(1, 0, 0);
  s.bitangent = float3(0, 1, 0);
  const uint h = ScenerySeedAt(id, frame, 0);
  const float2 u = UnitPoint(uint2(h, Hash(h)));
  const float phi = 2 * kPi * u.x;
  float3 l = float3(sqrt(u.y) * float2(cos(phi), sin(phi)), sqrt(1 - u.y));
  const uint top = DaylightHint(s.normal, 4.0);
  const uint side = DaylightHint(float3(0.8, 0, 0.6), 8.0);
  const uint back = DaylightHint(-s.normal, 16.0);
  float3 check = l;
  if (any(SampleDaylight(s, uint4(back, 0, 0, 0), h, check) != float2(1, 0)) || any(check != l))
    return -1;
  const float2 pdf = SampleDaylight(s, uint4(top, side, top, back), Hash(Hash(h)), l);
  const float cosine = l.z / kPi;
  const float w = cosine / (pdf.x * cosine + pdf.y);
  if (!(l.z > 0 && abs(dot(l, l) - 1) < 1e-4 && pdf.x == 0.5 && w > 0 && w <= 2.00001)) return -1;
  // Deep in the top cap two proposals contribute. The third lies well outside it.
  if (l.z > 0.995 && abs(pdf.y - 1.0 / (3.0 * 2 * kPi * 0.01)) > 1e-4) return -1;
  return float2(w, w * l.z);
}

// A guide covering one octant. With the strand normal perpendicular to
// the geometric normal, the fold doubles the cosine density. The ordinary
// rays must recover the half of the lit area missing from the guide.
float3 HairTrial(uint2 pixel, uint frame, uint at) {
  SurfaceRays s = (SurfaceRays)0;
  s.normal = float3(1, 0, 0);
  s.geometric = float3(0, 0, 1);
  s.tangent = float3(0, 1, 0);
  s.bitangent = float3(0, 0, 1);
  const uint4 prefix = uint4(0, 0, 32, 64);
  [unroll] for (uint j = 0; j < 4; ++j) {
    State.Store4(at + 16 + j * 16, j < 2 ? 0u : 0x00ff0000u);
    State.Store4(at + 80 + j * 16, 0);
  }
  const uint seed = ScenerySeedAt(pixel, frame, 17u);
  const float density = 4.0 * 128 / prefix.w;
  float3 result = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    float3 d = RayDirectionStratified(s, pixel, frame, i, 4);
    if (abs(HairCosine(s, d) - 2 * d.x) > 1e-4) return -1;
    const float w = HairOpening(at, s, d, density);
    result += w * float3(1, d.x, d.y > 0 ? 1 : 0);
    d = HairGuideRay(at, prefix, seed, i, 4);
    if (any(d < -1e-5) || abs(dot(d, d) - 1) > 1e-4) return -1;
    const float p = HairCosine(s, d);
    result += (p / (4 * p + density)) * float3(1, d.x, 1);
  }
  return result;
}

// Two bands of 64 equal-area bins. One quarter of the guide points below
// the surface. Rejection must keep the upper hemisphere's energy intact.
float4 HairLightTrial(uint2 pixel, uint frame, uint at) {
  SurfaceRays s = (SurfaceRays)0;
  s.normal = float3(1, 0, 0);
  s.geometric = float3(0, 0, 1);
  s.tangent = float3(0, 1, 0);
  s.bitangent = float3(0, 0, 1);
  [loop] for (uint j = 0; j < 512; j += 4) {
    const uint mass = j / 64 == 1 ? 1 : j / 64 == 5 ? 3 : 0;
    State.Store4(at + kHairLightBins + j * 4, mass);
  }
  State.Store4(at, uint4(0, 64, 0, 0));
  State.Store4(at + 16, uint4(0, 192, 0, 0));
  [unroll] for (uint j = 0; j < 2; ++j) {
    State.Store4(at + 32 + 32 + j * 16, 8);
    State.Store4(at + 32 + 160 + j * 16, 24);
  }
  const uint total = HairLightTotal(at);
  if (total != 256) return -1;
  const uint seed = ScenerySeedAt(pixel, frame, 29u);
  const uint count = 1 + (frame & 1u);
  float4 result = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    uint bin;
    float3 d;
    if (i < 4 - count) {
      d = RayDirectionStratified(s, pixel, frame, i, 4);
      bin = HairBin(d);
    } else {
      d = HairLightRay(at, total, seed, i - (4 - count), count, bin);
      if (bin / 64 != 1 && bin / 64 != 5) return -1;
      if (d.z < 0) result.w += 1.0 / count;
      if (d.z <= 0 || d.x <= 0) continue;
    }
    const float w = HairLightWeight(at, total, count, bin, HairCosine(s, d));
    if (!(w >= 0 && w <= 2.00001)) return -1;
    result.xyz += 0.25 * w * float3(1, d.x, d.y > 0 ? 1 : 0);
  }
  return result;
}

[numthreads(8, 8, 1)]
void Main(uint3 tid : SV_DispatchThreadID) {
  const uint block = 4u * kPairEvery;
  if (tid.x >= block / 2 || tid.y >= block) return;
  const uint2 offset = uint2(47, 39) * block;
  uint2 a, b;
  PairAt(tid.xy + offset * uint2(1, 2) / 2u, tid.z, a, b);
  const uint at = (tid.z * block + tid.y) * (block / 2) + tid.x;
  // Four equal-area rings crossed with four angular sectors. Each pixel uses one sample per ring,
  // one per sector and one per quadrant of the sampling square. Across frames all 16 combinations occur.
  uint bins = 0;
  [unroll] for (uint k = 0; k < 4; ++k) {
    const uint2 cell = uint2(4 * SunDiscPoint(tid.xy, tid.z, k, 4u));
    bins |= 1u << (cell.x + 4 * cell.y);
  }
  const uint2 p = offset + tid.xy;
  const uint cells = SceneryCell(p, tid.z) | (SceneryCell(p + uint2(1, 0), tid.z) << 8) |
                     (SceneryCell(p + uint2(0, 1), tid.z) << 16) | (SceneryCell(p, tid.z + 1) << 24);
  Out.Store2(at * 60 + 16, uint2(bins, cells));
  Out.Store2(at * 60 + 24, asuint(DaylightTrial(p, tid.z)));
  Out.Store3(at * 60 + 32, asuint(HairTrial(p, tid.z, at * kHairLightNext)));
  Out.Store4(at * 60 + 44, asuint(HairLightTrial(p, tid.z, at * kHairLightNext)));
  const float2 ua = ScenerySample(a, tid.z, Hash(a.x ^ Hash(a.y)), Hash(tid.z));
  const float2 ub = ScenerySample(b, tid.z, Hash(b.x ^ Hash(b.y)), Hash(tid.z));
  if (any(ua < 0) || any(ua >= 1) || any(ub < 0) || any(ub >= 1)) {
    Out.Store4(at * 60, uint4(0, 0, 0, 0));
    return;
  }
  const uint2 ca = uint2(ua * 3.0), cb = uint2(ub * 3.0);
  Out.Store4(at * 60, uint4(a - offset, b - offset) |
             uint4(ca.x, ca.y, cb.x, cb.y) << 16);
}
