// Copy the verified full cuts' weighted clips and the tree's per-vertex animation.
// The descriptor tables belong to the original deforming base pass. Never keep a game handle after replay.
// SPDX-License-Identifier: MIT
ByteAddressBuffer Keys[] : register(t0, space9);
ByteAddressBuffer Weights[] : register(t0, space10);
ByteAddressBuffer Pivots[] : register(t0, space11);
StructuredBuffer<uint> Ids[] : register(t0, space12);
RWByteAddressBuffer Survey : register(u0);
RWByteAddressBuffer Cache : register(u1);
cbuffer State : register(b0) { uint ready; };

uint Mix(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  return x ^ (x >> 16);
}

static const uint3 kAt = uint3(0, 2964, 15196);
static const uint3 kSize = uint3(2963, 12232, 2588);
static const uint3 kSum = uint3(0x9d0e6b40, 0xd24d505e, 0xd619d3ee);
static const uint3 kXor = uint3(0xf5185ed0, 0x51367178, 0x9fc794b2);
static const uint kHalf = 17784 * 4;
groupshared uint total, check, invalid;

// Prefab 15 uses per-vertex offsets. Keep the two full-cut index ranges and 12 frames of half3 offsets.
// A different buffer must never replace the last verified clip. Only Publish writes its live half.
static const uint kTreeStart = 2 * kHalf;
static const uint kTreeWords = 32044 + 2 * 12 * 17492;
void StageTree(uint lane) {
  uint e = 0;
  for (; e < 64; ++e) {
    if ((Survey.Load(40 + 4 * (e / 32)) & (1u << (e % 32))) &&
        all(Survey.Load2(64 + e * 64) == uint2(0x5471e927, 0x8d592a03))) break;
  }
  if (e >= 64) return;
  uint bytes, count, stride;
  Keys[e].GetDimensions(bytes);
  Ids[e].GetDimensions(count, stride);
  if (bytes < 54543168 + 3358464 || count < 1289967 || stride != 4) return;
  if (lane == 0) total = check = invalid = 0;
  GroupMemoryBarrierWithGroupSync();
  uint sum = 0, bits = 0;
  for (uint i = lane; i < kTreeWords; i += 256) {
    uint value;
    if (i < 32044) {
      value = Ids[e][i < 13468 ? 1244059 + i : 1271391 + i - 13468];
      if (value != 0xffffffffu && value >= 17492) InterlockedOr(invalid, 1);
    } else {
      uint at = i - 32044;
      value = Keys[e].Load(54543168 + (at / 2) * 16 + (at % 2) * 4);
    }
    Cache.Store(kTreeStart + i * 4, value);
    uint hash = Mix(value ^ Mix(i));
    sum += hash;
    bits ^= hash;
  }
  InterlockedAdd(total, sum);
  InterlockedXor(check, bits);
  GroupMemoryBarrierWithGroupSync();
  if (!lane && !invalid && total == 0x364fe0e5 && check == 0xe6a583cd) Survey.InterlockedOr(60, 8);
}


[numthreads(256, 1, 1)]
void Stage(uint part : SV_GroupID, uint lane : SV_GroupIndex) {
  if (ready & (1u << part)) return;
  if (part == 3) {
    StageTree(lane);
    return;
  }
  uint e = 0;
  for (; e < 64; ++e) {
    if ((Survey.Load(40 + 4 * (e / 32)) & (1u << (e % 32))) &&
        all(Survey.Load2(64 + e * 64) == uint2(0x038b8541, 0x4f0fe1a4))) break;
  }
  if (e >= 64) return;
  uint a, b, c, count, stride;
  Keys[e].GetDimensions(a);
  Weights[e].GetDimensions(b);
  Pivots[e].GetDimensions(c);
  Ids[e].GetDimensions(count, stride);
  if (a < 49920 || b < 225056 || c < 448 || count < 124205 || stride != 4) return;
  if (lane == 0) {
    total = check = invalid = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  uint acc = 0, bits = 0;
  const uint first = uint3(60724, 100083, 122585)[part];
  const uint weights = uint3(86976, 173520, 218576)[part];
  const uint frames = uint3(24960, 42240, 46080)[part];
  const uint pivots = uint3(224, 384, 416)[part];
  for (uint i = lane; i < kSize[part]; i += 256) {
    uint v = 0;
    if (i < 960) v = Keys[e].Load(frames + 4 * i);
    else if (i < 968) v = Pivots[e].Load(pivots + 4 * (i - 960));
    else {
      const uint id = Ids[e][first + i - 968];
      if (id < uint3(1204, 11264, 1620)[part]) v = Weights[e].Load(weights + id * 4);
      else if (id != 0xffffffffu) InterlockedOr(invalid, 1);
    }
    Cache.Store(4 * (kAt[part] + i), v);
    uint h = Mix(v ^ Mix(i));
    acc += h;
    bits ^= h;
  }
  InterlockedAdd(total, acc);
  InterlockedXor(check, bits);
  GroupMemoryBarrierWithGroupSync();
  if (!lane) {
    Survey.Store(48 + part * 4, total);
    if (!invalid && total == kSum[part] && check == kXor[part]) Survey.InterlockedOr(60, 1u << part);
  }
}

[numthreads(256, 1, 1)]
void Publish(uint part : SV_GroupID, uint lane : SV_GroupIndex) {
  if (part == 3) {
    if (!(Survey.Load(60) & 8)) return;
    for (uint n = lane; n < kTreeWords; n += 256) {
      uint at = kTreeStart + n * 4;
      Cache.Store(at + kTreeWords * 4, Cache.Load(at));
    }
    return;
  }
  if (!(Survey.Load(60) & (1u << part)) || Survey.Load(48 + part * 4) != kSum[part]) return;
  for (uint i = lane; i < kSize[part]; i += 256) {
    uint at = 4 * (kAt[part] + i);
    Cache.Store(kHalf + at, Cache.Load(at));
  }
}
