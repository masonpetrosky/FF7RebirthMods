// The offline test's own passes for stage 5 step 2 (tests/gi_test.cpp; docs/plan.md, stage 5, "Step 2"):
//   Reference (REFERENCE=1): the light our pass (src/gi.hlsl, Light) estimates, estimated another way, at every
//       `step`-th pixel of the view rect each way: rays from the same start (surface_rays.hlsli) but uniform over the
//       shading normal's hemisphere (PCG random numbers, weight 2 cos), mirrored above the geometric surface as ours
//       are, so both estimate the mean of L(mirrored w) cos / pi; a hit's radiance and the sky as ours (gi_light.hlsli:
//       the hits checked on their own, the normals below, the albedo by tests/albedo_test.cpp). Sums of the samples'
//       radiance into Out (float4 a reference pixel: .w counts the samples).
//   Normals (NORMALS=1): per pixel of the view rect the camera's ray to its surface point; where it hits ours there
//       (within 10 cm), the hit's normal (gi_light.hlsli) against G-buffer A's, and the depth's geometric normal
//       (surface_rays.hlsli) against G-buffer A's, in degrees, and what was hit: float4 a pixel into Out.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
ByteAddressBuffer AlbedoRecords : register(t7);
ByteAddressBuffer AlbedoTiles : register(t8);
ByteAddressBuffer SectionAlbedo : register(t9);
ByteAddressBuffer Soup : register(t10);
RWByteAddressBuffer Out : register(u1);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  // As gi.hlsl's Light (src/gi.cpp, LightInputs).
  float normal_bias;
  float normal_scale;
  uint rays_and_frame;   // here: samples a dispatch (low 16 bits), the dispatch's index (high 16 bits)
  uint out_pitch;        // Normals: pixels per row in Out
  uint alpha_records;
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint albedo_tiles;
  uint section_slots;
  uint environment_instances;
  uint soup_triangles;
  float pre_exposure;
  float3 sun_color;
  float sky_on;
  float3 to_sun;
  float max_distance;
  uint samples_pitch;
  // The reference's own (its single words first: a float3 starts a new 16-byte row, tests/gi_test.cpp packs to match).
  uint step;             // every step-th pixel each way
  uint ref_pitch;        // reference pixels per row in Out
  uint seed;
  float3 sky_color;      // the sky's colour (nits), as Level found it
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"
#include "gi_light.hlsli"

#if REFERENCE

// PCG (O'Neill), as Jarzynski and Olano's hash.
uint Pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float Random(inout uint state) { return float(Pcg(state) >> 8) * (1.0 / 16777216.0); }

[numthreads(8, 8, 1)] void Reference(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const uint samples = rays_and_frame & 0xFFFFu, dispatch = rays_and_frame >> 16;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(dispatch * 0xCB1AB31Fu ^ seed)));
  float3 sum = 0;
  for (uint i = 0; i < samples; ++i) {
    const float z = Random(state), phi = 2 * kPi * Random(state);
    const float r = sqrt(max(0.0, 1 - z * z));
    float3 direction = normalize(r * cos(phi) * s.tangent + r * sin(phi) * s.bitangent + z * s.normal);
    const float below = dot(direction, s.geometric);
    if (below < 0) direction -= 2 * below * s.geometric;  // mirrored above the geometric surface, as ours
    RayDesc ray;
    ray.Origin = s.origin;
    ray.Direction = direction;
    ray.TMin = s.bias;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;
    TraceScene(query, ray, kGiCasters);
    float3 radiance = 0;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      const float3 hit = ray.Origin + ray.Direction * query.CommittedRayT();
      radiance = HitRadiance(query, ray.Direction, hit, normal_bias + normal_scale * length(hit - camera));
    } else if (sky_on != 0) {
      radiance = SkyShare(direction) * sky_color;
    }
    sum += radiance * (2 * z);  // uniform over the hemisphere: L cos / pdf / pi = 2 L cos
  }
  const uint at = (id.y * ref_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#elif NORMALS

static const float kDegrees = 57.2957795;

[numthreads(8, 8, 1)] void Normals(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint at = (id.y * out_pitch + id.x) * 16;
  const float device_z = Depth.Load(int3(pixel, 0));
  float4 result = float4(-1, -1, 0, 0);  // .z: 0 nothing of ours, 1 an environment hit, 2 a character's or prop's
  if (device_z > 0) {
    const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    const float3 gbuffer = s.normal;
    result.y = acos(clamp(dot(s.geometric, gbuffer), -1.0, 1.0)) * kDegrees;
    RayQuery<RAY_FLAG_NONE> query;
    if (TraceCameraTo(query, s.surface)) {
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      const float3 direction = normalize(s.surface - camera);
      const float3 n = HitNormal(query, direction);
      result.x = acos(clamp(dot(n, gbuffer), -1.0, 1.0)) * kDegrees;
      result.z = query.CommittedInstanceIndex() < environment_instances ? 1 : 2;
    }
  }
  Out.Store4(at, asuint(result));
}

#endif
