// Stage 4, the characters and props: the sections' albedo averages (section_albedo.hlsli has the sampling and the
// buffer's layout; docs/plan.md, "Stage 4", "Design: the characters and props").
//   Reset (64):    the slots in Resets (reset_count of them, uint each) cleared: a slot a new section has taken starts
//                  from no average and no sums.
//   Finalize (64): each slot's sums of the frames since the last Finalize taken into its average, then cleared: with
//                  n samples of mean m, weight' = min(weight + n, kWeightCap), average' = average + (m - average) n /
//                  weight' (the plain mean until the cap, then a running one that follows a section that changes).
//   SampleCS (8, 8): the offline test's compute form of the game form's sampling (SampleSection in our screen
//                  passes): a thread a cell of the grid over the view rect, its pixel the cell's `sample_cell` place.
// Bindings: the table t0-t2 (the scene depth, G-buffer A, G-buffer B) and t7 (G-buffer C, its sRGB view), the scene
// and the alpha test's buffers t3-t6, AlbedoRecords t8, Resets t9, SectionAlbedo u2, View b1, the constants b0 space99.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferB : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);  // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
Texture2D<float4> GBufferC : register(t7);
ByteAddressBuffer AlbedoRecords : register(t8);
ByteAddressBuffer Resets : register(t9);
RWByteAddressBuffer SectionAlbedo : register(u2);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  uint alpha_records, alpha_uv_slots, alpha_mask_slots;
  uint sample_cell;
  uint section_slots;
  uint reset_count;
};

#include "alpha.hlsli"
#include "scene_rays.hlsli"
#include "section_albedo.hlsli"

static const float kWeightCap = 16384;  // survey.hpp kSectionWeightCap

[numthreads(64, 1, 1)] void Reset(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= reset_count) return;
  const uint slot = Resets.Load(thread.x * 4);
  if (slot >= section_slots) return;
  SectionAlbedo.Store4(slot * kSectionBytes, uint4(0, 0, 0, 0));
  SectionAlbedo.Store4(slot * kSectionBytes + 16, uint4(0, 0, 0, 0));
}

[numthreads(64, 1, 1)] void Finalize(uint3 thread : SV_DispatchThreadID) {
  const uint slot = thread.x;
  if (slot >= section_slots) return;
  const uint4 sums = SectionAlbedo.Load4(slot * kSectionBytes + 16);
  if (sums.w == 0) return;
  const float4 average = asfloat(SectionAlbedo.Load4(slot * kSectionBytes));
  const float n = float(sums.w);
  const float3 mean = float3(sums.xyz) / (n * kSectionSumScale);
  const float weight = min(average.w + n, kWeightCap);
  const float3 blended = average.rgb + (mean - average.rgb) * (n / weight);
  SectionAlbedo.Store4(slot * kSectionBytes, asuint(float4(blended, weight)));
  SectionAlbedo.Store4(slot * kSectionBytes + 16, uint4(0, 0, 0, 0));
}

[numthreads(8, 8, 1)] void SampleCS(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 within = id.xy * kSampleGrid + uint2(sample_cell & 0xFFu, (sample_cell >> 8) & 0xFFu);
  if (sample_cell == 0xFFFFFFFFu || within.x >= rect_size.x || within.y >= rect_size.y) return;
  SampleSection(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within);
}
