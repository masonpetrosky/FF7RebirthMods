// SPDX-License-Identifier: MIT
// Only environment triangle records with a live signature can use the private tail.
// Character, strand, clothing, prop and missing-data decisions take the regular path.
#include "lighting/leaf_layout.h"
static const uint kLeafTail = FF7RT_PATTERN_SLOTS * FF7RT_PATTERN_BYTES;
#include "gpu/view_point.hlsli"
Texture2D<float> CorelLeaf : register(t0, space97);
Texture2D<float> MeadowLeaf : register(t1, space97);
SamplerState LeafAniso : register(s0, space97);
cbuffer LeafOptions : register(b0, space97) {
  uint leaf_enabled;
  float leaf_cutoff;
};
float NativeOpacity(bool corel, uint side, float2 uv, float2 dx, float2 dy) {
  if (corel) return CorelLeaf.SampleGrad(LeafAniso, uv, dx, dy);
  return MeadowLeaf.SampleGrad(LeafAniso, uv, dx, dy, int2(0, 0), float(9 - firstbithigh(side)));
}

// Intersect a pixel step with the candidate plane in object space, then
// express the offset in UV coordinates using its two edge vectors.
float2 LeafDp(float3 a, float3 b, float2 ua, float2 ub, float3 d, float3 change, inout bool ok) {
  float3 side = cross(b, d);
  float det = dot(a, side);
  if (abs(det) < 1.e-10) {
    ok = false;
    return 0.;
  }
  return (ua * dot(change, side) + ub * dot(change, cross(d, a))) / det;
}
float3 ReceiverOffset(float3 ray, float3 shift, float3 normal) {
  float den = dot(ray + shift, normal);
  if (abs(den) < .01 * length(ray)) return shift;
  return shift - (ray + shift) * (dot(shift, normal) / den);
}

template <typename Q>
bool LeafKeep(inout Q q, uint2 pixel, float deviceZ, float3 normal, bool sun, uint limit, inout uint used) {
  uint inst = q.CandidateInstanceID(), geom = q.CandidateGeometryIndex(), prim = q.CandidatePrimitiveIndex();
  float2 bary = q.CandidateTriangleBarycentrics();
  if (!leaf_enabled || (!sun && !(leaf_cutoff > 0)) || q.CandidateInstanceIndex() >= limit ||
      (inst & kAlphaNoRecord) != 0u || inst + geom >= alpha_records)
    return EnvironmentKeeps(inst, geom, prim, bary);
  uint2 rec = Records.Load2((inst + geom) * 8);
  uint slot = rec.y & 4095u;
  if ((rec.y >> 30) != 3 || (rec.x & ~kAlphaSoupSlot) != 0u || slot >= alpha_mask_slots || rec.x >= alpha_uv_slots ||
      prim >= alpha_uv_slots - rec.x || alpha_mask_slots > 4096 || !(deviceZ > 0))
    return EnvironmentKeeps(inst, geom, prim, bary);
  uint head = alpha_mask_slots * kAlphaSlotBytes + kLeafTail;
  uint tag = Masks.Load(head + 4 * slot);
  bool corel = tag == FF7RT_LEAF_TAG;
  if (!corel && (tag < (FF7RT_BLADE_TAG | 6u) || tag > (FF7RT_BLADE_TAG | 9u)))
    return EnvironmentKeeps(inst, geom, prim, bary);
  const uint levels = ((2u << (tag & 15u)) - 1u) << (corel ? 0u : 16u);
  if ((levels & leaf_enabled) != levels) return EnvironmentKeeps(inst, geom, prim, bary);
  uint side = 1u << (tag & 15);
  uint captured = min(512u, side);
  if (((rec.y >> 12) & 511u) + 1 != captured || ((rec.y >> 21) & 511u) + 1 != captured)
    return EnvironmentKeeps(inst, geom, prim, bary);
  uint tri = rec.x + prim;
  float2 uv = CandidateUv(tri, bary);
  if (!all(isfinite(uv))) {
    used |= 128u;
    return true;
  }
  float2 va = CandidateUv(tri, float2(0, 0));
  float2 ua = CandidateUv(tri, float2(1, 0)) - va, ub = CandidateUv(tri, float2(0, 1)) - va;
  float3 v = asfloat(LeafVertices.Load3(36 * tri));
  float3 a = asfloat(LeafVertices.Load3(36 * tri + 12)) - v, b = asfloat(LeafVertices.Load3(36 * tri + 24)) - v;
  float3 d = q.CandidateObjectRayDirection();
  float3x3 it = (float3x3)q.CandidateWorldToObject3x4();
  float2 size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  float2 ndc = ((float2(pixel) + .5 - ViewRows[FF7RT_ROW_RECT_MIN].xy) / size - .5) * float2(2, -2);
  float2 signs = 1. - 2. * float2(pixel & 1u);
  float3 surface = Unproject(ndc, deviceZ);
  float3 to = surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  float3 rx = Unproject(ndc + float2(2. * signs.x / size.x, 0), deviceZ) - surface;
  float3 ry = Unproject(ndc - float2(0, 2. * signs.y / size.y), deviceZ) - surface;
  float2 dx, dy;
  bool ok = true;
  if (sun) {
    // Parallel rays from adjacent points on the receiving plane. The sun pass uses zero sampler bias.
    dx = LeafDp(a, b, ua, ub, d, mul(it, ReceiverOffset(to, rx, normal)), ok);
    dy = LeafDp(a, b, ua, ub, d, mul(it, ReceiverOffset(to, ry, normal)), ok);
  } else {
    float scale = rcp(max(length(to), 1.e-3));
    float3 x = mul(it, rx * scale), y = mul(it, ry * scale);
    // The captured prepass gives SampleBias the w component of View_TemporalSamplerBias.
    float f = exp2(ViewRows[FF7RT_ROW_TEMPORAL_SAMPLER_BIAS].w) * q.CandidateTriangleRayT();
    dx = LeafDp(a, b, ua, ub, d + x, x, ok) * f;
    dy = LeafDp(a, b, ua, ub, d + y, y, ok) * f;
  }
  if (!ok || !all(isfinite(float4(dx, dy))) || any(abs(float4(dx, dy)) > 2048.)) {
    used |= 128u;
    return MaskAt(rec.y, uv).kept;
  }
  used |= corel ? 1u : (1u << (1u + (9u - (tag & 15u))));
  float red = NativeOpacity(corel, side, uv, dx, dy);
  return red >= (sun ? .5 : leaf_cutoff);
}

template <typename Q>
void LeafTrace(inout Q q, RayDesc ray, uint mask, uint2 pixel, float z, float3 normal, bool sun, uint limit,
               out uint used) {
  used = 0;
  q.TraceRayInline(Scene, kAsDrawn, mask, ray);
  while (q.Proceed()) {
    if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && LeafKeep(q, pixel, z, normal, sun, limit, used))
      q.CommitNonOpaqueTriangleHit();
  }
}
