// Costa prefab 1. Pose point 18 exactly or share four strengths among its placements.
// SPDX-License-Identifier: MIT
#include "geometry/wind_fade.hlsli"

ByteAddressBuffer Copies : register(t0);
RWByteAddressBuffer Arena : register(u0);
RWByteAddressBuffer Soup : register(u1);
RWByteAddressBuffer Uvs : register(u2);
RWByteAddressBuffer Records : register(u3);
RWByteAddressBuffer Albedo : register(u4);
cbuffer Globals : register(b0) { float4 Origin; };
cbuffer View : register(b1) { float4 Rows[174]; };
cbuffer PoseConstants : register(b2) {
  uint cache, indices, placement_at, primitive_at;
  uint first, second, destination, records_first;
  float3 group_origin;
  uint records_out;
  uint placements_out, blas_low, blas_high, blas_stride;
};

float3 Offset(uint id) {
  uint2 pair = Arena.Load2(cache + id * 8);
  return f16tof32(uint3(pair.x & 65535, pair.x >> 16, pair.y & 65535));
}

float Strength(uint i) {
  const uint4 head = Copies.Load4(placement_at + 32 * i);
  if ((head.x & 0x3fffffff) != 1) return 0;
  const float4 q = asfloat(Copies.Load4(placement_at + 32 * i + 16));
  const float4 sphere = asfloat(Copies.Load4(primitive_at + 96));
  const float rate = asfloat(Copies.Load(primitive_at + 140));
  const float3 centre = ((asfloat(head.yzw) + group_origin) + Origin.xyz) + Rotate(q, sphere.xyz);
  const float3 forward = float3(Rows[28].z, Rows[29].z, Rows[30].z);
  return WindFade(centre - Rows[75].xyz, forward, Rows[172].x, sphere.w, rate);
}

[numthreads(64, 1, 1)]
void Pose(uint3 thread : SV_DispatchThreadID) {
  const uint t = thread.x, pose = thread.y;
  if (t >= 59935) return;
  const bool last = t >= 50344;
  const uint src = last ? second + (t - 50344) : first + t;
  const uint dst = destination + pose * 59935 + t;
  if (t == 0 || t == 50344) {
    const uint from = records_first + uint(last), to = records_out + pose * 2 + uint(last);
    Records.Store2(to * 8, uint2(dst, Records.Load(from * 8 + 4)));
    Albedo.Store(to * 4, Albedo.Load(from * 4));
  }
  Uvs.Store3(dst * 12, Uvs.Load3(src * 12));
  const float speed = asfloat(Copies.Load(primitive_at + 124));
  const float phase = Rows[173].y * 59.9401 * speed + 1.5;
  const bool clock_ok = phase >= 0 && phase < 2147483648.0;
  if (pose == 0 && t < 97) {
    uint4 entry = 0;
    const float amount = Strength(t);
    if (clock_ok && amount > 0 && amount <= 1) {
      const uint level = blas_stride ? uint(round(amount * 4)) : uint(t == 18);
      if (level > 0) {
        const uint low = blas_low + (level - 1) * blas_stride;
        entry = uint4(low, blas_high + uint(low < blas_low), records_out + (level - 1) * 2, 2);
      }
    }
    Arena.Store4(placements_out + t * 16, entry);
  }
  const float weight = blas_stride ? (pose + 1) * 0.25 : Strength(18);
  const bool valid = clock_ok && weight > 0 && weight <= 1;
  const uint b = valid ? (uint)phase % 12 : 0, a = (b + 11) % 12;
  const uint3 corners = Arena.Load3(indices + t * 12);
  [unroll] for (uint k = 0; k < 3; ++k) {
    float3 position = asfloat(Soup.Load3(src * 36 + k * 12));
    if (valid && corners[k] < 54484) {
      uint id = Arena.Load(cache + 12 * 10257 * 8 + corners[k] * 4);
      if (id < 10257) {
        float3 delta = lerp(Offset(a * 10257 + id), Offset(b * 10257 + id), frac(phase));
        position += delta * weight;
      }
    }
    Soup.Store3(dst * 36 + k * 12, asuint(position));
  }
}
