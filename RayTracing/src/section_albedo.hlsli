// Stage 4, the characters and props (docs/plan.md, "Stage 4", "Design: the characters and props"): each section's
// albedo as the game's own pixel shaders made it, sampled from the G-buffer where the section is seen. Our screen
// passes' game forms (sun_shadow.hlsl, ao.hlsl: PIXEL) and section_albedo.hlsl (the offline test's compute form)
// include it after alpha.hlsli; the includer declares:
//   Texture2D<float> Depth; Texture2D<float4> GBufferB;  // the scene depth; G-buffer B (.r metallic)
//   Texture2D<float4> GBufferC;          // G-buffer C, through the game's sRGB view (the base colour, linear)
//   RaytracingAccelerationStructure Scene; float4 ViewRows[] (view_layout.h);
//   ByteAddressBuffer AlbedoRecords;     // uint per mesh record (as Records): a section's kAlbedoSection | slot
//   RWByteAddressBuffer SectionAlbedo;   // kSectionBytes a slot: its average (float3, linear) and weight (float),
//                                        // then this frame's sums (uint3 at 1 / kSectionSumScale) and their count
//   uint sample_cell;                    // the cell of the 16 x 16 grid this pass samples: x | y << 8; ~0 none
//   uint section_slots;                  // SectionAlbedo's slots
// Every read and write is checked against those sizes (and alpha.hlsli's limits) first.
// SPDX-License-Identifier: MIT

static const uint kSectionBytes = 32, kSectionSumScale = 1024, kSampleGrid = 16;
static const uint kSectionRecordKind = 2;  // AlbedoRecords: a section's record (survey.hpp kAlbedoSection)

// When `pixel` is this pass's cell of the grid over the view rect: a ray from the camera to the depth's surface (the
// alpha test as everywhere); where its nearest hit is within 10 cm of that surface and its record is a section's, the
// G-buffer's albedo there (base colour x (1 - metallic)) is added to that section's sums.
void SampleSection(uint2 pixel) {
  if (sample_cell == 0xFFFFFFFFu) return;
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const int2 within = int2(pixel) - int2(rect_min);
  if (any(within < 0) || uint(within.x) % kSampleGrid != (sample_cell & 0xFFu) ||
      uint(within.y) % kSampleGrid != ((sample_cell >> 8) & 0xFFu))
    return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;  // the sky (reverse Z)
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
  const float4 h = ndc.x * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD] +
                   ndc.y * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 1] +
                   device_z * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 2] +
                   ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 3];
  const float3 surface = h.xyz / h.w, camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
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
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT || query.CommittedRayT() < distance - 10) return;
  const uint id = query.CommittedInstanceID();
  if ((id & kAlphaNoRecord) != 0) return;
  const uint index = id + query.CommittedGeometryIndex();
  if (index >= alpha_records || index < id) return;
  const uint record = AlbedoRecords.Load(index * 4);
  const uint slot = record & 0x3FFFFFFFu;
  if ((record >> 30) != kSectionRecordKind || slot >= section_slots) return;
  const float metallic = saturate(GBufferB.Load(int3(pixel, 0)).r);
  const float3 albedo = saturate(GBufferC.Load(int3(pixel, 0)).rgb) * (1 - metallic);
  const uint3 q = uint3(albedo * kSectionSumScale + 0.5);
  const uint at = slot * kSectionBytes + 16;
  SectionAlbedo.InterlockedAdd(at, q.x);
  SectionAlbedo.InterlockedAdd(at + 4, q.y);
  SectionAlbedo.InterlockedAdd(at + 8, q.z);
  SectionAlbedo.InterlockedAdd(at + 12, 1);
}
