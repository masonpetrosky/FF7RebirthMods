// Direct wind in the masked environment prepass. Offline inputs from tools/rdc/verify_foliage.py.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Inputs : register(t0);
ByteAddressBuffer Animation : register(t1);
RWByteAddressBuffer Clip : register(u0);
cbuffer Limits : register(b0) {
  uint count;
  uint bytes;
};

float3 Rotate(float4 q, float3 p) {
  float3 t = 2 * cross(q.xyz, p);
  return p + q.w * t + cross(q.xyz, t);
}

float WindFade(float3 relative, float3 forward, float nearPlane, float radius, float rate) {
  float z = dot(relative, forward);
  if (z + radius <= nearPlane) return 1;
  float d2 = dot(relative, relative);
  float lateral = sqrt(max(0, d2 - z * z));
  float tangent = sqrt(max(0, d2 - radius * radius));
  float cosine = (z * tangent - radius * lateral) / max(d2, 1e-20);
  if (d2 < radius * radius || nearPlane > tangent * cosine) {
    float dz = nearPlane - z;
    float edge = lateral + sqrt(max(0, radius * radius - dz * dz));
    // The prepass adds the edge distance to the squared near distance before normalizing.
    cosine = nearPlane / (nearPlane * nearPlane + edge);
  }
  return saturate(1 - rate * cosine * max(nearPlane, z - radius));
}

#include "foliage_wind.hlsli"

[numthreads(64, 1, 1)]
void Main(uint i : SV_DispatchThreadID) {
  if (i >= count) return;
  const uint info = 2816;  // first 176 View rows, then a 144-byte primitive record
  uint at = info + 144 + i * 48;
  float3 p = asfloat(Inputs.Load3(at));
  uint id = Inputs.Load(at + 12);
  float3 world = asfloat(Inputs.Load3(at + 16));
  float4 q = asfloat(Inputs.Load4(at + 32));
  if (id != 0xffffffff && ((Inputs.Load(info + 12) >> 2) & 3) == 1) {
    float4 sphere = asfloat(Inputs.Load4(info + 96));
    float3 relative = (world + Rotate(q, sphere.xyz)) - asfloat(Inputs.Load3(1200));
    float3 forward = asfloat(uint3(Inputs.Load(456), Inputs.Load(472), Inputs.Load(488)));
    float fade = WindFade(relative, forward, asfloat(Inputs.Load(2752)), sphere.w, asfloat(Inputs.Load(info + 140)));
    if (fade > 0) {
      float phase = asfloat(Inputs.Load(2772)) * 59.9401 * asfloat(Inputs.Load(info + 124)) + Inputs.Load(info);
      p += fade * Wind(id, Inputs.Load(info + 16), Inputs.Load(info + 48), Inputs.Load(info + 52), phase);
    }
  }
  precise float3 translated = Rotate(q, p) + (world + asfloat(Inputs.Load3(1248)));
  float4 clip = translated.x * asfloat(Inputs.Load4(0)) + translated.y * asfloat(Inputs.Load4(16)) +
                translated.z * asfloat(Inputs.Load4(32)) + asfloat(Inputs.Load4(48));
  Clip.Store4(i * 16, asuint(clip));
}
