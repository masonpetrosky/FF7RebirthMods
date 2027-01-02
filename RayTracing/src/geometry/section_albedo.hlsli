// Stage 4, the characters and props (docs/plan.md, "Stage 4", "Design: the characters and props"): each section's
// albedo as the game's own pixel shaders made it, sampled from the G-buffer where the section is seen. Our screen
// passes' game forms (sun_shadow.hlsl, ao.hlsl: PIXEL) and section_albedo.hlsl (the offline test's compute form)
// include it after alpha.hlsli and scene_rays.hlsli; the includer declares:
//   Texture2D<float> Depth; Texture2D<float4> GBufferB;  // the scene depth; G-buffer B (.r metallic)
//   Texture2D<float4> GBufferC;          // G-buffer C, through the game's sRGB view (the base colour, linear)
//   RaytracingAccelerationStructure Scene; float4 ViewRows[] (view_layout.h);
//   ByteAddressBuffer AlbedoRecords;     // uint per mesh record (as Records): a section's kAlbedoSection | slot;
//                                        // a RWByteAddressBuffer where the includer defines
//                                        // LEARN_ENVIRONMENT_ALBEDO 1: an environment mesh's colour is learned too
//   RWByteAddressBuffer SectionAlbedo;   // kSectionBytes a slot: its average (float3, linear) and weight (float),
//                                        // then this frame's sums (uint3 at 1 / kSectionSumScale) and their count
//   uint sample_cell;                    // the cell of the 16 x 16 grid this pass samples: x | y << 8; ~0 none
//   uint section_slots;                  // SectionAlbedo's slots
// Every read and write is checked against those sizes (and alpha.hlsli's limits) first.
// SPDX-License-Identifier: MIT

static const uint kSectionBytes = 64, kSectionSumScale = 1024, kSampleGrid = 16;
static const uint kEmissiveSumScale = 16, kEmissiveGrid = 4;
static const uint kSectionRecordKind = 2;  // AlbedoRecords: a section's record (survey.hpp kAlbedoSection)

#if LEARN_ENVIRONMENT_ALBEDO
#include "geometry/learned_albedo.hlsli"

float3 EnvironmentColour(uint2 pixel) {
  const float metallic = saturate(GBufferB.Load(int3(pixel, 0)).r);
  return saturate(GBufferC.Load(int3(pixel, 0)).rgb) * (1 - metallic);
}

// An environment mesh whose material has no tile (its record's kind 0 or 1; `index` its mesh record) seen at `pixel`:
// the G-buffer's albedo there (base colour x (1 - metallic)) blended into the record's learned colour, an eighth a
// sample (the first taken whole), by a compare-exchange that gives way to any other write since `record` was read (a
// capture's tile among them: mesh_records.hlsl writes it over a learned colour).
void LearnEnvironmentAlbedo(uint index, uint record, uint2 pixel) {
  const float3 albedo = EnvironmentColour(pixel);
  const float3 before = AlbedoLearned(record) ? LearnedAlbedo(record) : albedo;
  uint was;
  AlbedoRecords.InterlockedCompareExchange(index * 4, record, LearnedRecord(record, lerp(before, albedo, 0.125)), was);
}
#endif

// When `pixel` is this pass's cell of the grid over the view rect: a ray from the camera to the depth's surface (the
// alpha test as everywhere); where its nearest hit is within 10 cm of that surface and its record is a section's, the
// G-buffer's albedo there (base colour x (1 - metallic)) is added to that section's sums; where it is an environment
// mesh's without a tile, learned into its record (LEARN_ENVIRONMENT_ALBEDO).
void SampleSection(uint2 pixel) {
  if (sample_cell == 0xFFFFFFFFu) return;
  const int2 within = int2(pixel) - int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  if (any(within < 0) || uint(within.x) % kSampleGrid != (sample_cell & 0xFFu) ||
      uint(within.y) % kSampleGrid != ((sample_cell >> 8) & 0xFFu))
    return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;  // the sky (reverse Z)
  RayQuery<RAY_FLAG_NONE> query;
  if (!TraceCameraTo(query, SurfaceAt(int2(pixel), device_z))) return;
  const uint id = query.CommittedInstanceID();
  if ((id & kAlphaNoRecord) != 0) return;
  const uint index = id + query.CommittedGeometryIndex();
  if (index >= alpha_records || index < id) return;
  const uint record = AlbedoRecords.Load(index * 4);
#if LEARN_ENVIRONMENT_ALBEDO
  if ((record >> 30) < kSectionRecordKind) {
    LearnEnvironmentAlbedo(index, record, pixel);
    return;
  }
#endif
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
