// Stage 4, the characters and props: the sections' albedo averages (section_albedo.hlsli has the sampling and the
// buffer's layout; docs/plan.md, "Stage 4", "Design: the characters and props").
//   Reset (64):    the slots in Resets (reset_count of them, uint each) cleared: a slot a new section has taken starts
//                  from no average and no sums.
//   Finalize (64): each slot's sums of the frames since the last Finalize taken into its average, then cleared: with
//                  n samples of mean m, weight' = min(weight + n, kWeightCap), average' = average + (m - average)
//                  min(n / weight', 1) (the plain mean until the cap, then a running one that follows a section that
//                  changes; a frame of more samples than the cap is taken whole, never stepped past).
//   SampleCS (8, 8): the offline test's compute form of the game form's sampling (SampleSection in our screen
//                  passes): a thread a cell of the grid over the view rect, its pixel the cell's `sample_cell` place.
// Bindings: the table t0-t2 (the scene depth, G-buffer A, G-buffer B) and t7 (G-buffer C, its sRGB view), the scene
// and the alpha test's buffers t3-t6, AlbedoRecords t8 (u5 in SampleCS and EMISSIVE_UAV: they learn an environment
// mesh's colour, learned_albedo.hlsli), Resets t9, SectionAlbedo u2, View b1, the constants b0 space99.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);
ByteAddressBuffer SceneColorRows : register(t1);  // placed-footprint R16G16B16A16_FLOAT copy of pre-lamp SceneColor
Texture2D<float4> GBufferB : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);  // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
Texture2D<float4> GBufferC : register(t7);
#if EMISSIVE
ByteAddressBuffer AlbedoRecords : register(t8);
#else
RWByteAddressBuffer AlbedoRecords : register(u5);  // the sampling forms learn an environment mesh's colour into it
#define LEARN_ENVIRONMENT_ALBEDO 1
#endif
ByteAddressBuffer Resets : register(t9);
RWByteAddressBuffer SectionAlbedo : register(u2);  // At a cut only, uint4 sums per mesh in separate scratch.
RWByteAddressBuffer Fit : register(u3);  // scene_fit.hlsl's verdict (0 when our scene fits the view)

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  uint alpha_records, alpha_uv_slots, alpha_mask_slots;
  uint sample_cell;  // At a cut the grid spacing, or zero to clear the sums.
  uint section_slots;
  uint reset_count;
#if EMISSIVE || EMISSIVE_UAV
  uint scene_pitch;       // EMISSIVE: bytes per row in SceneColorRows; EMISSIVE_UAV: flags (bit 0 emissive, bit 1 albedo)
  uint scene_size;        // width | (height << 16) of SceneColorRows / view rect
  float inv_pre_exposure; // 1 / View_PreExposure: converts pre-exposed SceneColor to absolute linear nits
#endif
};

#include "lighting/alpha.hlsli"
#include "lighting/scene_rays.hlsli"
#include "geometry/section_albedo.hlsli"

static const float kWeightCap = 16384;          // survey.hpp kSectionWeightCap
static const float kEmissiveWeightCap = 4096;   // survey.hpp kEmissiveWeightCap
static const float kEmissiveMaxSample = 2000;   // survey.hpp kEmissiveMaxSample: per-pixel clamp (nits) so uint32
                                                // sums never overflow

[numthreads(64, 1, 1)] void Reset(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= reset_count) return;
  const uint slot = Resets.Load(thread.x * 4);
  if (slot >= section_slots) return;
  const uint base = slot * kSectionBytes;
  SectionAlbedo.Store4(base, uint4(0, 0, 0, 0));
  SectionAlbedo.Store4(base + 16, uint4(0, 0, 0, 0));
  SectionAlbedo.Store4(base + 32, uint4(0, 0, 0, 0));
  SectionAlbedo.Store4(base + 48, uint4(0, 0, 0, 0));
}

// Each slot's frame sums blended into its average: n samples at n / weight, the weight capped (the older samples'
// share fades past it), and the step at most the whole way to the frame's mean. Without that bound a frame with more
// samples than the cap stepped past its own mean, and past twice the cap overshot it by more than the gap, the sign
// turning each frame: a glowing prop near the camera, over more than 8192 of a frame's emissive samples (the grid takes
// a pixel in 16: some 4-6% of the view), had its glow grow 2x a frame to 10^20 (2026-12-11: hall runs that went white,
// docs/recon.md).
[numthreads(64, 1, 1)] void Finalize(uint3 thread : SV_DispatchThreadID) {
  const uint slot = thread.x;
  if (slot >= section_slots) return;
  const uint base = slot * kSectionBytes;
  const uint4 sums = SectionAlbedo.Load4(base + 16);
  if (sums.w != 0) {
    const float4 average = asfloat(SectionAlbedo.Load4(base));
    const float n = float(sums.w);
    const float3 mean = float3(sums.xyz) / (n * kSectionSumScale);
    const float weight = min(average.w + n, kWeightCap);
    const float3 blended = average.rgb + (mean - average.rgb) * min(n / weight, 1.0);
    SectionAlbedo.Store4(base, asuint(float4(blended, weight)));
    SectionAlbedo.Store4(base + 16, uint4(0, 0, 0, 0));
  }
  const uint4 em_sums = SectionAlbedo.Load4(base + 48);
  if (em_sums.w != 0) {
    const float4 em_avg = asfloat(SectionAlbedo.Load4(base + 32));
    const float n = float(em_sums.w);
    const float3 mean = float3(em_sums.xyz) / (n * kEmissiveSumScale);
    const float weight = min(em_avg.w + n, kEmissiveWeightCap);
    const float3 blended = em_avg.rgb + (mean - em_avg.rgb) * min(n / weight, 1.0);
    SectionAlbedo.Store4(base + 32, asuint(float4(blended, weight)));
    SectionAlbedo.Store4(base + 48, uint4(0, 0, 0, 0));
  }
}

[numthreads(8, 8, 1)] void SampleCS(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 within = id.xy * kSampleGrid + uint2(sample_cell & 0xFFu, (sample_cell >> 8) & 0xFFu);
  if (sample_cell == 0xFFFFFFFFu || within.x >= rect_size.x || within.y >= rect_size.y) return;
  SampleSection(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within);
}

#if EMISSIVE
// Samples pre-lamp SceneColor (base-pass emissive only) on a 4x4 grid into SectionAlbedo's emissive half (+48..+63).
// Traces kDynamic (0x04) first so RT cores skip 100% of static environment BVHs on ~90% of pixels, verifying no static
// environment triangle lies closer before accumulating.
[numthreads(8, 8, 1)] void SampleEmissiveCS(uint3 id : SV_DispatchThreadID) {
  if (sample_cell == 0xFFFFFFFFu || !(inv_pre_exposure > 0) || Fit.Load(0) != 0) return;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 within = id.xy * kEmissiveGrid + uint2(sample_cell & 0xFFu, (sample_cell >> 8) & 0xFFu);
  if (within.x >= rect_size.x || within.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within;
  if (pixel.x >= (scene_size & 0xFFFFu) || pixel.y >= (scene_size >> 16)) return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = max(0.0, distance - 10.0);
  ray.TMax = distance + 10.0;
  RayQuery<RAY_FLAG_NONE> dyn;
  TraceScene(dyn, ray, 0x04u);
  if (dyn.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return;
  ray.TMax = dyn.CommittedRayT();
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> env;
  env.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0x02u, ray);
  while (env.Proceed()) {
    if (env.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(env.CandidateInstanceID(), env.CandidateGeometryIndex(), env.CandidatePrimitiveIndex(),
                         env.CandidateTriangleBarycentrics())) {
      env.CommitNonOpaqueTriangleHit();
      break;
    }
  }
  if (env.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return;
  const uint hit_id = dyn.CommittedInstanceID();
  if ((hit_id & kAlphaNoRecord) != 0) return;
  const uint index = hit_id + dyn.CommittedGeometryIndex();
  if (index >= alpha_records || index < hit_id) return;
  const uint record = AlbedoRecords.Load(index * 4);
  const uint slot = record & 0x3FFFFFFFu;
  if ((record >> 30) != kSectionRecordKind || slot >= section_slots) return;
  const uint2 raw = SceneColorRows.Load2(pixel.y * scene_pitch + pixel.x * 8);
  const float3 c = float3(f16tof32(raw.x), f16tof32(raw.x >> 16), f16tof32(raw.y));
  const float3 em = all(isfinite(c)) ? clamp(max(c, 0) * inv_pre_exposure, 0, kEmissiveMaxSample) : 0;
  const uint3 q = uint3(em * kEmissiveSumScale + 0.5);
  const uint at = slot * kSectionBytes + 48;
  if (q.x != 0) SectionAlbedo.InterlockedAdd(at, q.x);
  if (q.y != 0) SectionAlbedo.InterlockedAdd(at + 4, q.y);
  if (q.z != 0) SectionAlbedo.InterlockedAdd(at + 8, q.z);
  SectionAlbedo.InterlockedAdd(at + 12, 1);
}
#endif

#if EMISSIVE_UAV
// Even a 16384 x 16384 view can put every 8 x 8 sample on one white mesh without overflowing a uint.
static const uint kArrivalScale = 1023;

// The nearest surface around the raster depth. A tile or a section always keeps its own record.
void LearnVisibleEnvironment(uint2 pixel, float3 surface, bool sum) {
  RayQuery<RAY_FLAG_NONE> seen;
  if (!TraceCameraToNear(seen, surface)) return;
  const uint base = seen.CommittedInstanceID();
  const uint index = base + seen.CommittedGeometryIndex();
  if ((base & kAlphaNoRecord) != 0 || index >= alpha_records || index < base) return;
  const uint record = AlbedoRecords.Load(index * 4);
  if ((record >> 30) >= kSectionRecordKind) return;
  if (!sum) {
    LearnEnvironmentAlbedo(index, record, pixel);
    return;
  }
  const uint3 q = uint3(EnvironmentColour(pixel) * kArrivalScale + 0.5);
  const uint at = index * 16;
  SectionAlbedo.InterlockedAdd(at, q.x);
  SectionAlbedo.InterlockedAdd(at + 4, q.y);
  SectionAlbedo.InterlockedAdd(at + 8, q.z);
  SectionAlbedo.InterlockedAdd(at + 12, 1);
}

// One thread per record. Before tracing, clear this cut's sums. After tracing, give each visible mesh
// one mean in linear light. A competing sample can no longer discard the others in its wave, nor
// can the order of waves on a patterned material decide the colour that lights the first frame.
[numthreads(256, 1, 1)] void ArrivalMeansCS(uint id : SV_DispatchThreadID) {
  if (id >= alpha_records) return;
  if (sample_cell == 0) {
    SectionAlbedo.Store4(id * 16, 0);
    return;
  }
  const uint4 sum = SectionAlbedo.Load4(id * 16);
  if (sum.w == 0) return;
  const uint record = AlbedoRecords.Load(id * 4);
  if ((record >> 30) >= kSectionRecordKind) return;
  const float3 colour = float3(sum.xyz) / (float(sum.w) * kArrivalScale);
  AlbedoRecords.Store(id * 4, LearnedRecord(record, colour));
}

// Before the first bounce of a shot, while the meshes it sees may still be waiting for their tiles. One depth ray
// per 8 x 8 pixels. SampleGI has no SceneColor UAV, and only the environment needs a colour here.
[numthreads(8, 8, 1)] void ArrivalCS(uint3 id : SV_DispatchThreadID) {
  if (Fit.Load(0) != 0) return;
  const uint2 within = id.xy * sample_cell + sample_cell / 2;
  if (any(within >= uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy))) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (device_z > 0) LearnVisibleEnvironment(pixel, SurfaceAt(int2(pixel), device_z), true);
}

RWTexture2D<float4> SceneColorUav : register(u4);  // game's OutTextureColor UAV (pre-lamp base-pass emissive)

// PathTraced zero-copy variant run at AtCompositeDirect right before DirectLightPT: reads OutTextureColor UAV
// directly (zero CopyTextureRegion, zero SceneColor barriers), sampling base-pass emissive (+48..+63) on a 4x4 grid
// and diffuse section albedo (+16..+31) from GBufferB/GBufferC on the 16x16 sub-grid (since AoPS/SunPS are skipped in
// PathTraced mode).
[numthreads(8, 8, 1)] void SampleEmissiveUavCS(uint3 id : SV_DispatchThreadID) {
  if (sample_cell == 0xFFFFFFFFu || !(inv_pre_exposure > 0) || Fit.Load(0) != 0) return;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 within = id.xy * kEmissiveGrid + uint2(sample_cell & 0xFFu, (sample_cell >> 8) & 0xFFu);
  if (within.x >= rect_size.x || within.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within;
  uint sc_w, sc_h;
  SceneColorUav.GetDimensions(sc_w, sc_h);
  if (pixel.x >= sc_w || pixel.y >= sc_h) return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  // The albedo's sub-grid (a 16th of the 4 x 4 grid's pixels, a different one each frame).
  const bool albedo_cell = (scene_pitch & 2u) != 0 && ((within.x >> 2) & 3u) == (reset_count & 3u) &&
                           ((within.y >> 2) & 3u) == ((reset_count >> 8) & 3u);
  if (albedo_cell) LearnVisibleEnvironment(pixel, surface, false);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = max(0.0, distance - 10.0);
  ray.TMax = distance + 10.0;
  RayQuery<RAY_FLAG_NONE> dyn;
  TraceScene(dyn, ray, 0x04u);
  if (dyn.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return;
  ray.TMax = dyn.CommittedRayT();
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> env;
  env.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0x02u, ray);
  while (env.Proceed()) {
    if (env.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(env.CandidateInstanceID(), env.CandidateGeometryIndex(), env.CandidatePrimitiveIndex(),
                         env.CandidateTriangleBarycentrics())) {
      env.CommitNonOpaqueTriangleHit();
      break;
    }
  }
  if (env.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return;
  const uint hit_id = dyn.CommittedInstanceID();
  if ((hit_id & kAlphaNoRecord) != 0) return;
  const uint index = hit_id + dyn.CommittedGeometryIndex();
  if (index >= alpha_records || index < hit_id) return;
  const uint record = AlbedoRecords.Load(index * 4);
  const uint slot = record & 0x3FFFFFFFu;
  if ((record >> 30) != kSectionRecordKind || slot >= section_slots) return;
  if ((scene_pitch & 1u) != 0) {
    const float3 c = SceneColorUav[pixel].rgb;
    const float3 em = all(isfinite(c)) ? clamp(max(c, 0) * inv_pre_exposure, 0, kEmissiveMaxSample) : 0;
    const uint3 q = uint3(em * kEmissiveSumScale + 0.5);
    const uint at = slot * kSectionBytes + 48;
    if (q.x != 0) SectionAlbedo.InterlockedAdd(at, q.x);
    if (q.y != 0) SectionAlbedo.InterlockedAdd(at + 4, q.y);
    if (q.z != 0) SectionAlbedo.InterlockedAdd(at + 8, q.z);
    SectionAlbedo.InterlockedAdd(at + 12, 1);
  }
  if (albedo_cell) {
    const float metallic = saturate(GBufferB.Load(int3(pixel, 0)).r);
    const float3 albedo = saturate(GBufferC.Load(int3(pixel, 0)).rgb) * (1 - metallic);
    const uint3 qa = uint3(albedo * kSectionSumScale + 0.5);
    const uint at_a = slot * kSectionBytes + 16;
    SectionAlbedo.InterlockedAdd(at_a, qa.x);
    SectionAlbedo.InterlockedAdd(at_a + 4, qa.y);
    SectionAlbedo.InterlockedAdd(at_a + 8, qa.z);
    SectionAlbedo.InterlockedAdd(at_a + 12, 1);
  }
}
#endif
