// Stage 2: the sun's visibility per pixel by ray tracing (docs/plan.md, "Stage 2 design"). From the scene depth's
// surface point (the pixel's centre at its device depth, taken back to translated world with View_ClipToTranslatedWorld,
// as the depth check does), one ray toward the sun (DeferredLightUniforms_Direction, toward the light) against our TLAS:
// visible when nothing is hit, masked surfaces tested as in the check (alpha.hlsli). The ray starts off the surface:
// along the G-buffer normal (GBufferA: rgb * 2 - 1) by normal_bias + normal_scale * distance from the camera, and
// toward the sun by light_bias, because our triangles are the finest LOD resident while the game draws distant meshes
// coarser (docs/recon.md, capture session 3), and the depth is quantized. A surface facing away from the sun gets no
// ray (the game's lighting multiplies by N.L anyway), nor does the sky.
//   Visibility (8, 8): per pixel of the view rect, a uint into Out: 255 visible, 0 shadowed (a ray hit), 2 facing away
//                      from the sun, 3 the sky (the offline test's form; in game the same function feeds the light
//                      attenuation texture's .x and .y).
// SPDX-License-Identifier: MIT

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5
RaytracingAccelerationStructure Scene : register(t2);
ByteAddressBuffer Records : register(t3);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t4);
ByteAddressBuffer Masks : register(t5);
RWByteAddressBuffer Out : register(u0);
#if DETAIL
RWByteAddressBuffer Detail : register(u1);  // the test's diagnosis: 32 bytes a pixel, the ray's committed hit
#endif

cbuffer View : register(b1) {
  float4 ViewRows[160];  // ClipToTranslatedWorld rows 48-51, TranslatedWorldCameraOrigin 76, ViewRectMin 158, size 159
};
cbuffer Constants : register(b0, space99) {
  float3 to_sun;        // DeferredLightUniforms_Direction: toward the light, unit length
  float normal_bias;    // cm
  float normal_scale;   // per cm of distance from the camera
  float light_bias;     // cm
  uint out_pitch;       // pixels per row in Out
  uint shadow_unused0;
};

#include "alpha.hlsli"

float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[48] + ndc.y * ViewRows[49] + device_z * ViewRows[50] + ViewRows[51];
  return h.xyz / h.w;
}

static const uint kVisible = 255, kShadowed = 0, kFacingAway = 2, kSky = 3;
static const uint kCasters = 0x01;  // InstanceMask bit of what casts shadows (draws.hpp)

// The sun's visibility at a pixel of the view rect: kVisible, kShadowed, kFacingAway or kSky. DETAIL: `detail` gets
// the hit's instance index, instance ID, geometry index, primitive index, distance and translated world position.
uint SunVisibility(uint2 pixel, out uint4 detail0, out uint4 detail1) {
  detail0 = uint4(0xFFFFFFFFu, 0, 0, 0);
  detail1 = uint4(0, 0, 0, 0);
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return kSky;  // reverse Z
  const float2 rect_min = ViewRows[158].xy, rect_size = ViewRows[159].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float3 surface = Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  if (dot(normal, to_sun) <= 0) return kFacingAway;
  const float distance = length(surface - ViewRows[76].xyz);
  RayDesc ray;
  ray.Origin = surface + normal * (normal_bias + normal_scale * distance) + to_sun * light_bias;
  ray.Direction = to_sun;
  ray.TMin = 0;
  ray.TMax = 1e7;  // 100 km
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kCasters, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return kVisible;
  const float t = query.CommittedRayT();
  detail0 = uint4(query.CommittedInstanceIndex(), query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                  query.CommittedPrimitiveIndex());
  detail1 = uint4(asuint(t), asuint(ray.Origin + ray.Direction * t));
  return kShadowed;
}

[numthreads(8, 8, 1)] void Visibility(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[159].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[158].xy) + id.xy;
  uint4 detail0, detail1;
  Out.Store((id.y * out_pitch + id.x) * 4, SunVisibility(pixel, detail0, detail1));
#if DETAIL
  Detail.Store4((id.y * out_pitch + id.x) * 32, detail0);
  Detail.Store4((id.y * out_pitch + id.x) * 32 + 16, detail1);
#endif
}
