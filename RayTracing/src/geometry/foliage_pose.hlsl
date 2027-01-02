// Three weighted Gongaga plants and a tree with per-vertex offsets. One selection per group and view.
// SPDX-License-Identifier: MIT
#include "geometry/wind_fade.hlsli"
#include "geometry/weighted_wind.hlsli"
ByteAddressBuffer Copies : register(t0);
RWByteAddressBuffer Arena : register(u0);
RWByteAddressBuffer Soup : register(u1);
RWByteAddressBuffer Uvs : register(u2);
RWByteAddressBuffer Records : register(u3);
RWByteAddressBuffer Albedo : register(u4);
cbuffer Globals : register(b0) { float4 Origin; };
cbuffer View : register(b1) { float4 Rows[174]; };
cbuffer Constants : register(b2) {
  uint cache, indices, points, primitives;
  uint3 src;
  uint destination;
  float3 group_origin;
  uint records_first;
  uint placements, records_out, report, available;
  uint2 address;
  uint2 unused_align;
  uint3 strides;
};
static const uint3 kFirst = uint3(90943, 103298, 103705);
static const uint3 kCount = uint3(9274, 407, 2424);
static const uint3 kMesh = uint3(7, 12, 13);
static const uint3 kSlots = uint3(2, 1, 3);
static const uint3 kStart = uint3(0, 2, 3);
static const uint3 kTriangles = uint3(3007, 8280, 1466);
static const uint3 kClip = uint3(0, 2964, 15196);
static const uint3 kIndex = uint3(0, 3007, 11287);
static const uint3 kSoup = uint3(0, 6014, 14294);

uint Strength(uint part, uint i) {
  uint4 head = Copies.Load4(points + 32 * i);
  if ((head.x & 0x3fffffffu) != kMesh[part]) return 0;
  float4 q = asfloat(Copies.Load4(points + 32 * i + 16));
  uint at = primitives + 144 * kMesh[part];
  float4 sphere = asfloat(Copies.Load4(at + 96));
  float3 delta = ((asfloat(head.yzw) + group_origin) + Origin.xyz) + Rotate(q, sphere.xyz) - Rows[75].xyz;
  float3 forward = float3(Rows[28].z, Rows[29].z, Rows[30].z);
  float z = dot(forward, delta);
  // Off-camera spheres must not displace visible poses when the near plane clips their bound.
  float3 sx = float3(Rows[0].x, Rows[1].x, Rows[2].x);
  float3 sy = float3(Rows[0].y, Rows[1].y, Rows[2].y);
  if (!(z > 0 && abs(dot(sx, delta)) <= z + sphere.w * sqrt(1 + dot(sx, sx)) &&
        abs(dot(sy, delta)) <= z + sphere.w * sqrt(1 + dot(sy, sy)))) return 0;
  float f = WindFade(delta, forward, Rows[172].x, sphere.w, asfloat(Copies.Load(at + 140)));
  return f > 0 && f <= 1 ? uint(round(f * 16)) : 0;
}

// The 18 placements of Gongaga prefab 15 are widely separated. Only the nearest visible
// one uses this BLAS. Evaluate the game fade continuously, including at the edge of the view.
void SelectTree() {
  uint best = 18;
  float nearest = 1.e30, weight = 0;
  uint base = primitives + 144 * 15;
  float4 sphere = asfloat(Copies.Load4(base + 96));
  float3 forward = float3(Rows[28].z, Rows[29].z, Rows[30].z);
  float3 sx = float3(Rows[0].x, Rows[1].x, Rows[2].x);
  float3 sy = float3(Rows[0].y, Rows[1].y, Rows[2].y);
  for (uint i = 0; i < 18; ++i) {
    Arena.Store4(placements + i * 16, 0);
    uint at = points + 32 * (507 + i);
    uint4 head = Copies.Load4(at);
    if ((head.x & 0x3fffffffu) != 15) continue;
    float3 delta = asfloat(head.yzw) + group_origin + Origin.xyz +
                   Rotate(asfloat(Copies.Load4(at + 16)), sphere.xyz) - Rows[75].xyz;
    float z = dot(forward, delta);
    float d = dot(delta, delta);
    if (z + sphere.w <= 0 || d >= nearest || abs(dot(sx, delta)) > z + sphere.w * sqrt(1+dot(sx,sx)) ||
        abs(dot(sy, delta)) > z + sphere.w * sqrt(1+dot(sy,sy))) continue;
    float f = WindFade(delta, forward, Rows[172].x, sphere.w, asfloat(Copies.Load(base + 140)));
    if (f > 0 && f <= 1 && Rows[173].y >= 0 && Rows[173].y < 10000000) {
      weight = f;
      best = i;
      nearest = d;
    }
  }
  if (best < 18) Arena.Store4(placements + best * 16, uint4(address, records_out, 2));
  Arena.Store(placements + 18 * 16, asuint(weight));
}

float3 TreeKey(uint key, uint id) {
  uint2 pair = Arena.Load2(cache + 32044 * 4 + 8 * (key * 17492 + id));
  return f16tof32(uint3(pair.x & 65535, pair.x >> 16, pair.y & 65535));
}

void PoseTree(uint t) {
  if (t >= 39522) return;
  uint part = t >= 22458 ? 1 : 0;
  uint from = src[part] + t - part * 22458, to = destination + t;
  if (t == part * 22458) {
    uint r = records_first + 30 + part;
    Records.Store2((records_out + part) * 8, uint2(to, Records.Load(r * 8 + 4)));
    Albedo.Store((records_out + part) * 4, Albedo.Load(r * 4));
  }
  Uvs.Store3(to * 12, Uvs.Load3(from * 12));
  float weight = asfloat(Arena.Load(placements + 18 * 16));
  float phase = weight > 0 ? Rows[173].y * 59.9401 * asfloat(Copies.Load(primitives + 15 * 144 + 124)) + 15.5 : 0;
  uint b = uint(phase) % 12, a = (b + 11) % 12;
  uint3 corners = Arena.Load3(indices + t * 12);
  [unroll] for (uint k = 0; k < 3; ++k) {
    float3 p = asfloat(Soup.Load3(from * 36 + k * 12));
    if (weight > 0 && corners[k] < 32044) {
      uint id = Arena.Load(cache + 4 * corners[k]);
      if (id < 17492) p += weight * lerp(TreeKey(a,id), TreeKey(b,id), frac(phase));
    }
    Soup.Store3(to * 36 + k * 12, asuint(p));
  }
}

groupshared uint levels;
[numthreads(256, 1, 1)]
void Select(uint part : SV_GroupID, uint lane : SV_GroupIndex) {
  if (available == 8) {
    if (!lane) SelectTree();
    return;
  }
  if (!lane) levels = 0;
  GroupMemoryBarrierWithGroupSync();
  uint first = kFirst[part], end = first + kCount[part];
  bool active = (available & (1u << part)) && Rows[173].y >= 0 && Rows[173].y < 10000000;
  uint mask = 0;
  for (uint i = first + lane; i < end; i += 256) {
    uint level = active ? Strength(part, i) : 0;
    Arena.Store(placements + (i - kFirst.x) * 16, level);
    if (level) mask |= 1u << level;
  }
  InterlockedOr(levels, mask);
  AllMemoryBarrierWithGroupSync();
  uint choices = 0, bits = levels;
  for (uint j = 0; j < kSlots[part] && bits; ++j) {
    uint level = firstbithigh(bits);
    bits ^= 1u << level;
    choices |= level << (j * 5);
  }
  if (!lane) Arena.InterlockedOr(report, choices << (kStart[part] * 5));
  for (uint index = first + lane; index < end; index += 256) {
    uint dst = placements + (index - kFirst.x) * 16;
    uint desired = Arena.Load(dst);
    uint4 entry = 0;
    for (uint pose = 0; desired && pose < kSlots[part]; ++pose) {
      if (desired != ((choices >> (pose * 5)) & 31u)) continue;
      uint offset = pose * strides[part];
      if (part > 0) offset += 2 * strides.x;
      if (part > 1) offset += strides.y;
      uint low = address.x + offset;
      entry = uint4(low, address.y + uint(low < address.x), records_out + kStart[part] + pose, 1);
    }
    Arena.Store4(dst, entry);
  }
}

float4 Half4(uint at) {
  uint2 raw = Arena.Load2(at);
  return f16tof32(uint4(raw.x & 65535, raw.x >> 16, raw.y & 65535, raw.y >> 16));
}

groupshared float3 pivots[4], shifts[4];
groupshared float4 rotations[4];
[numthreads(64, 1, 1)]
void Pose(uint3 thread : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
  if (available == 8) {
    PoseTree(thread.x);
    return;
  }
  const uint slot = thread.y, part = slot < 2 ? 0 : slot == 2 ? 1 : 2;
  const uint t = thread.x, n = kTriangles[part];
  if (!(available & (1u << part))) return;
  const uint clip = cache + 4 * kClip[part];
  const float amount = ((Arena.Load(report) >> (slot * 5)) & 31u) / 16.0;
  if (amount > 0) {
    if (lane < 4) {
      float speed = asfloat(Copies.Load(primitives + kMesh[part] * 144 + 124));
      float time = Rows[173].y * 59.9401 * speed + kMesh[part] + 0.5;
      uint b = uint(time) % 60, a = (b + 59) % 60;
      uint left = clip + 64 * a + 16 * lane, right = clip + 64 * b + 16 * lane;
      shifts[lane] = lerp(Half4(left).xyz, Half4(right).xyz, frac(time));
      rotations[lane] = InterpolateWind(Half4(left + 8), Half4(right + 8), frac(time));
      pivots[lane] = Half4(clip + 3840 + 8 * lane).xyz;
    }
    GroupMemoryBarrierWithGroupSync();
  }
  if (t >= n) return;
  const uint from = src[part] + t, to = destination + kSoup[part] + n * (slot - kStart[part]) + t;
  if (!t) {
    uint r = records_first + kMesh[part], target = records_out + slot;
    Records.Store2(target * 8, uint2(to, Records.Load(r * 8 + 4)));
    Albedo.Store(target * 4, Albedo.Load(r * 4));
  }
  Uvs.Store3(to * 12, Uvs.Load3(from * 12));
  uint3 v = Arena.Load3(indices + 12 * (kIndex[part] + t));
  [unroll] for (uint k = 0; k < 3; ++k) {
    float3 p = asfloat(Soup.Load3(from * 36 + k * 12));
    if (amount > 0 && v[k] < uint3(1995, 11264, 1620)[part]) {
      uint raw = Arena.Load(clip + 3872 + 4 * v[k]);
      float4 w = float4((raw >> uint4(0, 8, 16, 24)) & 255) * (amount / 255.0);
      float3 moved = p * saturate(1 - dot(w, float4(1, 1, 1, 1)));
      [unroll] for (uint j = 0; j < 4; ++j)
        moved += w[j] * (Rotate(rotations[j], p - pivots[j]) + pivots[j] + shifts[j]);
      p = moved;
    }
    Soup.Store3(to * 36 + k * 12, asuint(p));
  }
}
