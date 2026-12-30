// What the lamps bring to a point by one drawn at random (src/lamps/lamps.hlsli: LampsOverPiStochastic, for a ray's hit;
// AddedLight and AddedSeen, for a pixel), for tests/lamp_draws.hpp: a lane's sums over its draws, and over every lamp.
// SPDX-License-Identifier: MIT

#include "../src/gpu/view_layout.h"

RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
ByteAddressBuffer LampsIn : register(t12);
StructuredBuffer<float4> Points : register(t13);  // a point (translated world), its normal
RWStructuredBuffer<float4> Answers : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0) {
  uint alpha_records;
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint lamp_count;
  float3 pre;  // translated = world + pre
  uint picks;
  float most;   // what a lamp's light beside its own brings a surface that faces it at the most (nits; 0: as it comes)
  float alpha;  // the wall's roughness, squared: it shines for an eye 4 m before it
};

uint Pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float Random(inout uint state) { return float(Pcg(state) >> 8) * (1.0 / 16777216.0); }
void Basis(float3 n, out float3 t, out float3 b) {
  t = normalize(cross(abs(n.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0), n));
  b = cross(n, t);
}

#include "../src/lighting/alpha.hlsli"
#include "../src/lighting/scene_rays.hlsli"
#include "../src/lamps/lamps.hlsli"

static const uint kLanes = 64, kDraws = 128, kAnswers = 7, kEverything = 0xFF, kStatic = 0x02;
static const float kBias = 1;  // cm off the surface

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
// A sum's next term, and the sum of the squares of their luminances over it.
void Add(inout float4 sum, float3 light) { sum += float4(light, Luminance(light) * Luminance(light)); }

[numthreads(kLanes, 1, 1)] void Main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const float3 at = Points[group.x * 2].xyz, n = Points[group.x * 2 + 1].xyz;
  // Static probes compare with the exact centre-ray sum. The broad source's points ask as moving surfaces do.
  const uint mask = Points[group.x * 2].w > 0 ? kEverything : kStatic;
  uint state = (group.x * kLanes + lane + 1) * 0x9E3779B9u;
  Pcg(state);
  bool marked = false;
  float4 one = 0, marking = 0, added = 0, all_added = 0, gleamed = 0, all_gleamed = 0;
  Shine shine;
  shine.v = normalize(400 * n + float3(0, 130 - at.y, 60 - at.z));
  shine.nov = dot(n, shine.v);
  shine.f0 = 0.04;
  shine.alpha = alpha;
  shine.matt = 0.3;
  for (uint i = 0; i < kDraws; ++i) {
    uint marks;
    Add(one, LampsOverPiStochastic(at, n, kBias, mask, pre, state));
    Add(marking, LampsOverPiStochastic(at, n, kBias, mask, pre, state, marks, true));
    uint lamp;
    float3 light, gleam;
    if (AddedLight(at, n, pre, picks, most, shine, state, lamp, light, gleam) &&
        AddedSeen(lamp, at + n * kBias, pre, kEverything, state)) {
      Add(added, light);
      Add(gleamed, gleam);
    }
  }
  for (uint j = 0; j < lamp_count; ++j) {
    const AddedAt a = AddedFrom(j * 64, at, n, pre, most);
    if (!(a.share > 0)) continue;
    uint seen = 0;
    for (uint i = 0; i < kDraws; ++i) seen += AddedSeen(j * 64, at + n * kBias, pre, kEverything, state);
    all_added.rgb += a.colour * (a.share * a.nol * float(seen) / 3.14159265);
    all_gleamed.rgb += a.colour * (a.share * GleamOf(shine, n, a) * float(seen));
    // (The strongest lamp's.)
    all_added.w = max(all_added.w, a.share * a.nol * max(a.colour.r, max(a.colour.g, a.colour.b)) / 3.14159265);
  }
  const uint answer = (group.x * kLanes + lane) * kAnswers;
  Answers[answer] = float4(LampsOverPi(at, n, kBias, kEverything, pre, marked), 0);
  Answers[answer + 1] = one;
  Answers[answer + 2] = marking;
  Answers[answer + 3] = all_added;
  Answers[answer + 4] = added;
  Answers[answer + 5] = all_gleamed;
  Answers[answer + 6] = gleamed;
}
