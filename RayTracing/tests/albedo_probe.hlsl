// The offline test's primary rays for stage 4's checks (tests/albedo_test.cpp): per pixel of the view rect a ray from
// the camera through the pixel's surface point (the scene depth's), the alpha test as the game's masked materials cut
// (alpha.hlsli, as the sun's rays). Into Out, 16 bytes a pixel: the albedo at the hit (src/albedo.hlsli, float3) and
// a code:
//   kNone                   no hit within 10 cm of the surface (the sky, nothing of ours there, ours in front)
//   kNeutral                an environment hit whose material has no tile (the neutral grey)
//   kTile + tile            an environment hit with its material's tile
//   kSection | slot         a character's or prop's hit whose record names its section's slot
//   kNoSection              a character's or prop's hit with no section record
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
ByteAddressBuffer AlbedoRecords : register(t7);
ByteAddressBuffer AlbedoTiles : register(t8);
ByteAddressBuffer SectionAlbedo : register(t9);
RWByteAddressBuffer Out : register(u0);  // out_pitch pixels a row

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  uint out_pitch;
  uint alpha_records, alpha_uv_slots, alpha_mask_slots;
  uint albedo_tiles;
  uint environment_instances;
  uint section_slots;
};

#include "alpha.hlsli"
#include "albedo.hlsli"

static const uint kNone = 0, kNeutral = 1, kTile = 2, kSection = 0x40000000u, kNoSection = 0x80000000u;

float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD] +
                   ndc.y * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 1] +
                   device_z * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 2] +
                   ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 3];
  return h.xyz / h.w;
}

[numthreads(8, 8, 1)] void Probe(uint3 id : SV_DispatchThreadID) {
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  if (id.x >= uint(rect_size.x) || id.y >= uint(rect_size.y)) return;
  const uint2 pixel = uint2(rect_min) + id.xy;
  const uint at = (id.y * out_pitch + id.x) * 16;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) {  // the sky (reverse Z)
    Out.Store4(at, uint4(0, 0, 0, kNone));
    return;
  }
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float3 surface = Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = 0;
  ray.TMax = distance + 10;
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT || query.CommittedRayT() < distance - 10) {
    Out.Store4(at, uint4(0, 0, 0, kNone));
    return;
  }
  const uint instance_id = query.CommittedInstanceID(), geometry = query.CommittedGeometryIndex();
  const uint record = HitAlbedoRecord(instance_id, geometry);
  const uint kind = record >> 30, index = record & 0x3FFFFFFFu;
  uint code;
  if (query.CommittedInstanceIndex() < environment_instances)
    code = kind == kAlbedoKindTile && index < albedo_tiles ? kTile + index : kNeutral;
  else
    code = kind == kAlbedoKindSection && index < section_slots ? kSection | index : kNoSection;
  const float3 albedo =
      HitAlbedo(instance_id, geometry, query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics());
  Out.Store4(at, uint4(asuint(albedo), code));
}
