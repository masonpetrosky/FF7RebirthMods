// Direct and weighted wind in the masked environment prepass. Offline inputs from tools/rdc/verify_foliage.py.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Inputs : register(t0);
ByteAddressBuffer Animation : register(t1);
RWByteAddressBuffer Clip : register(u0);
cbuffer Limits : register(b0) {
  uint count;
  uint bytes;
};

#include "geometry/wind_fade.hlsli"
#include "foliage_wind.hlsli"

// Type 0, masked prepass. A stores four FP16 translation/rotation pairs per frame.
// B supplies one four-byte weight vector per deformation ID and C stores four pivots.
float4 WindRotation(uint at) {
  uint2 pair = Animation.Load2(at);
  return f16tof32(uint4(pair.x & 65535, pair.x >> 16, pair.y & 65535, pair.y >> 16));
}

#include "geometry/weighted_wind.hlsli"

bool InAnimation(uint2 span) {
  return (span.x & 3) == 0 && span.x <= bytes && span.y <= bytes - span.x;
}

float3 WeightedWind(float3 p, uint id, uint info, float phase, float fade) {
  uint2 keys = Inputs.Load2(info + 16), weights = Inputs.Load2(info + 24), pivots = Inputs.Load2(info + 32);
  uint frames = Inputs.Load(info + 48);
  if (!InAnimation(keys) || !InAnimation(weights) || !InAnimation(pivots) || !frames || frames > keys.y / 64 ||
      id >= weights.y / 4 || pivots.y < 32 || !(phase >= 0 && phase < 2147483648.0)) return p;
  float time = phase + 0.5, t = frac(time);
  uint b = (uint)time % frames, a = b == 0 ? frames - 1 : b - 1;
  uint packed = Animation.Load(weights.x + id * 4);
  float4 w = float4((packed >> uint4(0, 8, 16, 24)) & 255) * (fade / 255.0);
  float3 result = p * saturate(1 - dot(w, float4(1, 1, 1, 1)));
  [unroll] for (uint j = 0; j < 4; ++j) {
    uint first = keys.x + 64 * a + 16 * j;
    uint second = keys.x + 64 * b + 16 * j;
    float3 pivot = SampleOffset(pivots.x + 8 * j);
    float3 shift = lerp(SampleOffset(first), SampleOffset(second), t);
    float4 q = InterpolateWind(WindRotation(first + 8), WindRotation(second + 8), t);
    result += w[j] * (Rotate(q, p - pivot) + pivot + shift);
  }
  return result;
}

[numthreads(64, 1, 1)]
void Main(uint i : SV_DispatchThreadID) {
  if (i >= count) return;
  const uint info = 2816;  // first 176 View rows, then a 144-byte primitive record
  uint at = info + 144 + i * 48;
  float3 p = asfloat(Inputs.Load3(at));
  uint id = Inputs.Load(at + 12);
  float3 world = asfloat(Inputs.Load3(at + 16));
  float4 q = asfloat(Inputs.Load4(at + 32));
  uint kind = (Inputs.Load(info + 12) >> 2) & 3;
  if (id != 0xffffffff && kind <= 1) {
    float4 sphere = asfloat(Inputs.Load4(info + 96));
    float3 relative = (world + Rotate(q, sphere.xyz)) - asfloat(Inputs.Load3(1200));
    float3 forward = asfloat(uint3(Inputs.Load(456), Inputs.Load(472), Inputs.Load(488)));
    float fade = WindFade(relative, forward, asfloat(Inputs.Load(2752)), sphere.w, asfloat(Inputs.Load(info + 140)));
    if (fade > 0) {
      float phase = asfloat(Inputs.Load(2772)) * 59.9401 * asfloat(Inputs.Load(info + 124)) + Inputs.Load(info);
      if (kind == 0) p = WeightedWind(p, id, info, phase, fade);
      else p += fade * Wind(id, Inputs.Load(info + 16), Inputs.Load(info + 48), Inputs.Load(info + 52), phase);
    }
  }
  precise float3 translated = Rotate(q, p) + (world + asfloat(Inputs.Load3(1248)));
  float4 clip = translated.x * asfloat(Inputs.Load4(0)) + translated.y * asfloat(Inputs.Load4(16)) +
                translated.z * asfloat(Inputs.Load4(32)) + asfloat(Inputs.Load4(48));
  Clip.Store4(i * 16, asuint(clip));
}
