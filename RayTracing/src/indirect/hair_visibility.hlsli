// Directional sampling on hair. Two maps use the same 512 equal-area
// bins for openings and for bright hits. Their weights guide fresh rays.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_HAIR_VISIBILITY_HLSLI
#define FF7RT_HAIR_VISIBILITY_HLSLI

// Azimuth and height have equal solid angle per cell.
uint HairBin(float3 d) {
  const float phi = all(d.xy == 0) ? 0 : atan2(d.y, d.x);
  const uint x = min(31u, uint(saturate(phi * (0.5 / kPi) + 0.5) * 32));
  const uint y = min(15u, uint(saturate(d.z * 0.5 + 0.5) * 16));
  return y * 32 + x;
}

uint HairPrefixIndex(uint4 prefix, inout uint rank) {
  const uint i = uint(rank >= prefix.x) + uint(rank >= prefix.y) + uint(rank >= prefix.z);
  rank -= uint4(0, prefix.xyz)[i];
  return i;
}

// Pick set bit 'rank' of a nonempty word in a fixed number of steps.
uint HairBit(uint word, uint rank) {
  uint index = 0;
  [unroll] for (uint size = 16; size != 0; size >>= 1) {
    const uint count = countbits(word & ((1u << size) - 1u));
    if (rank >= count) {
      word >>= size;
      rank -= count;
      index += size;
    }
  }
  return index;
}

float3 HairBinDirection(uint row, uint column, float2 jitter) {
  const float phi = (column + jitter.x) * (2 * kPi / 32) - kPi;
  const float z = (row + jitter.y) * (2.0 / 16.0) - 1;
  return float3(sqrt(saturate(1 - z * z)) * float2(cos(phi), sin(phi)), z);
}

float3 HairGuideRay(uint at, uint4 prefix, uint seed, uint ray, uint count) {
  const uint h = Hash(seed ^ Hash(ray + 0x4c8f9a3du));
  const float u = float(h >> 8) * (1.0 / 16777216.0);
  uint rank = min(prefix.w - 1u, uint((ray + u) * prefix.w / count));
  const uint group = HairPrefixIndex(prefix, rank);
  const uint4 words = State.Load4(at + 16 + 16 * group);
  const uint4 n = countbits(words);
  const uint4 counts = uint4(n.x, n.x + n.y, n.x + n.y + n.z, n.x + n.y + n.z + n.w);
  const uint row = HairPrefixIndex(counts, rank);
  const uint column = HairBit(words[row], rank);
  const uint a = Hash(h);
  const float2 jitter = float2(a >> 8, Hash(a) >> 8) * (1.0 / 16777216.0);
  return HairBinDirection(group * 4 + row, column, jitter);
}

// RayDirectionOf folds the negative geometric hemisphere onto the positive
// one. Both preimages contribute to the cosine density. Densities here
// include a common factor of pi.
float HairCosine(SurfaceRays s, float3 d) {
  return max(dot(d, s.normal), 0) + max(dot(reflect(d, s.geometric), s.normal), 0);
}

// A second, independent distribution for nearby bounced light. Its
// weights only select directions. Always trace and shade a new ray.
// Four rays per pixel in a 64x64 tile leave 18 bits per sample in the
// 32-bit total. Quantization and the cap apply only to the proposal.
void RecordHairLight(uint at, uint bin, float3 radiance) {
  const uint weight = uint(min(262143.0, Luminance(radiance) * 4.0 + 0.5));
  if (weight) State.InterlockedAdd(at + kHairLightNext + bin * 4, weight);
}

uint HairLightTotal(uint at) {
  const uint4 c = State.Load4(at) + State.Load4(at + 16);
  return c.x + c.y + c.z + c.w;
}

// Descend three levels of eight. Subtracting the preceding weights
// leaves a rank local to the chosen child, including across empty bins.
uint HairLightChild(uint at, inout uint rank) {
  const uint4 a = State.Load4(at), b = State.Load4(at + 16);
  const uint first = a.x + a.y + a.z + a.w;
  const bool high = rank >= first;
  if (high) rank -= first;
  const uint4 c = high ? b : a;
  const uint4 prefix = uint4(c.x, c.x + c.y, c.x + c.y + c.z, 0);
  return (high ? 4 : 0) + HairPrefixIndex(prefix, rank);
}

float3 HairLightRay(uint at, uint total, uint seed, uint ray, uint count, out uint bin) {
  const uint h = Hash(seed ^ Hash(ray + 0x697a81b3u));
  const float u = float(h >> 8) * (1.0 / 16777216.0);
  uint rank = min(total - 1, uint((ray + u) * (float(total) / count)));
  const uint group = HairLightChild(at, rank);
  const uint row = group * 8 + HairLightChild(at + 32 + group * 32, rank);
  bin = row * 8 + HairLightChild(at + kHairLightBins + row * 32, rank);
  const uint a = Hash(h);
  const float2 jitter = float2(a >> 8, Hash(a) >> 8) * (1.0 / 16777216.0);
  return HairBinDirection(bin >> 5, bin & 31u, jitter);
}

// Four full rays in total. The final divide by four applies to both
// proposals. pi times the density in a bin is 128 times its probability.
float HairLightWeight(uint at, uint total, uint count, uint bin, float p) {
  const float q = 128.0 * State.Load(at + kHairLightBins + bin * 4) / total;
  return 4 * p / max(1e-20, (4 - count) * p + count * q);
}

// Feed only the ordinary samples into the map. The guided samples
// cannot reinforce their own choices. Balance weight is p/(4p + Nq).
float HairOpening(uint at, SurfaceRays s, float3 d, float scaled_density, bool record = true) {
  const uint bin = HairBin(d);
  const uint offset = (bin >> 5) * 4;
  const uint flag = 1u << (bin & 31u);
  if (record) State.InterlockedOr(at + 80 + offset, flag);
  if (scaled_density == 0 || (State.Load(at + 16 + offset) & flag) == 0) return 0.25;
  const float p = HairCosine(s, d);
  return p / (4.0 * p + scaled_density);
}

#endif
