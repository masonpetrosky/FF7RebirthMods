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
//   Paths (PATHS=1; tests/probes_test.cpp, the probes' brief's check 1): the light of every bounce at the reference's
//       pixels, the probes' reference: paths from the pixel's surface as Reference's first ray, then cosine-weighted
//       off each hit's normal with its albedo as the path's weight, the sun's light through a shadow ray at every
//       front-face hit and the game's lamps through one each (lamps.hlsli: `lamp_count` of LampsIn), the sky at a
//       miss, ended at an opaque back face (inside geometry) or after kPathHits hits, Russian roulette from the third; every ray into the environment alone (kStatic, as the probes'). `samples`
//       paths a dispatch (rays_and_frame's low 16 bits), their light summed into Out.
//   Facing (FACING=1; tests/probes_test.cpp): per pixel of the view rect, the face of our environment the camera's ray
//       meets: what DXR's front-face flag calls it, whether the instance mirrors, whether the triangle's winding normal
//       faces the camera (the probes tell inside from outside by the faces their rays meet).
//   OurDepth (OUR_DEPTH=1; tests/probes_test.cpp, the scene's fit): per pixel of the view rect the depth our scene
//       gives (the camera's ray through the pixel's centre into every instance; at a hit the device depth whose point
//       lies that far along it, by bisection through Unproject; else 0, the sky): a depth our scene fits by its making.
//   Above (ABOVE=1; tests/probes_test.cpp --above, the deck's teeth): our environment (kStatic, the probes' view) on a
//       grid in world space, a vertical ray per point: from sky_color = (x0, y0, z) world cm, `step` (a float's bits)
//       cm apart, ref_pitch points a row (x rising, rows y falling), straight down (seed bit 0 clear) or up (set). Out
//       per point: the hit's world z (or -1e9: none), then (seed bit 1 clear) 1 a front face (DXR's flag) + 2 a masked
//       surface's, the hit normal's z (HitNormal), the instance index; or (set) the hit normal.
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
#if PATHS
ByteAddressBuffer LampsIn : register(t12);  // lamps.hlsli's: the game's lamps
#endif
RWByteAddressBuffer Out : register(u1);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  // As gi.hlsl's Light (src/gi.cpp, LightInputs).
#include "light_constants.hlsli"
  // The reference's own (its single words first: a float3 starts a new 16-byte row, tests/gi_test.cpp packs to match).
  uint step;             // every step-th pixel each way
  uint ref_pitch;        // reference pixels per row in Out
  uint seed;
  float3 sky_color;      // the sky's colour (nits), as Level found it
#if PATHS
  uint lamp_count;       // lamps.hlsli's
#endif
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"
#include "gi_light.hlsli"
#if PATHS
#include "lamps.hlsli"
#endif

#if REFERENCE || PATHS

// PCG (O'Neill), as Jarzynski and Olano's hash.
uint Pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float Random(inout uint state) { return float(Pcg(state) >> 8) * (1.0 / 16777216.0); }

#endif

#if REFERENCE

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

#elif PATHS

static const uint kStatic = 0x02;  // InstanceMask bit of the environment alone (draws.hpp), as the probes'
#ifndef PATH_HITS
#define PATH_HITS 6  // the brief's; 16 for the light past the sixth bounce, 1 for one bounce (tests/probes_test.cpp)
#endif
static const uint kPathHits = PATH_HITS;

// A ray into the environment alone, a masked surface's back taken as a front (two-sided foliage, as the probes'):
// whether it hit, and at a front face.
bool TraceStatic(RayDesc ray, inout RayQuery<RAY_FLAG_NONE> query, out bool front) {
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  front = false;
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  front = query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t;
  return true;
}

[numthreads(8, 8, 1)] void Paths(uint3 id : SV_DispatchThreadID) {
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
    // The first ray as Reference's: uniform over the shading normal's hemisphere, mirrored above the geometric
    // surface, its weight 2 cos.
    const float z = Random(state), phi = 2 * kPi * Random(state);
    const float r = sqrt(max(0.0, 1 - z * z));
    float3 direction = normalize(r * cos(phi) * s.tangent + r * sin(phi) * s.bitangent + z * s.normal);
    const float below = dot(direction, s.geometric);
    if (below < 0) direction -= 2 * below * s.geometric;
    float3 weight = 2 * z;
    float3 origin = s.origin;
    float start = s.bias;
    for (uint hits = 0; hits < kPathHits; ++hits) {
      RayDesc ray;
      ray.Origin = origin;
      ray.Direction = direction;
      ray.TMin = start;
      ray.TMax = max_distance;
      RayQuery<RAY_FLAG_NONE> query;
      bool front;
      if (!TraceStatic(ray, query, front)) {
        if (sky_on != 0) sum += weight * SkyShare(direction) * sky_color;
        break;
      }
      if (!front) break;  // inside geometry: no light
      const float3 hit_point = ray.Origin + ray.Direction * query.CommittedRayT();
      const float bias = normal_bias + normal_scale * length(hit_point - camera);
      float3 n, albedo;
      const float3 sun = HitSunOverPi(query, direction, hit_point, bias, kStatic, n, albedo);
      bool marked = false;  // the probes' (lamps build 4); the reference has no averaging to take it
      const float3 lamps =
          LampsOverPi(hit_point, n, bias, kStatic, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, marked);
      sum += weight * albedo * (sun + lamps);
      weight *= albedo;
      if (hits >= 2) {  // Russian roulette from the third hit
        const float keep = min(max(max(weight.r, weight.g), weight.b), 0.95);
        if (!(Random(state) < keep)) break;
        weight /= keep;
      }
      // On, cosine-weighted off the hit's normal (its weight the albedo, taken above).
      const float u = Random(state), v = 2 * kPi * Random(state);
      float3 t, b;
      Basis(n, t, b);
      direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * n);
      origin = hit_point + n * bias;
      start = 0;
    }
  }
  const uint at = (id.y * ref_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#elif FACING

// Per pixel of the view rect the camera's ray to its surface point; where it hits ours there (within 10 cm; what the
// camera sees is a surface's outside): .x 1 where DXR calls the hit a front face (by our instances' flags), .y 1 where
// the instance's object-to-world mirrors (its determinant below 0), .z 1 where the triangle's winding normal in world
// space (cross(v1 - v0, v2 - v0) of the soup's positions turned by the instance) faces the camera (-1 where the soup
// does not hold the triangle, and for characters and props, never in it), .w 1 for an environment hit, 2 for a
// character's or prop's, else all 0.
[numthreads(8, 8, 1)] void Facing(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint at = (id.y * out_pitch + id.x) * 16;
  const float device_z = Depth.Load(int3(pixel, 0));
  float4 result = 0;
  if (device_z > 0) {
    const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    RayQuery<RAY_FLAG_NONE> query;
    if (TraceCameraTo(query, s.surface)) {
      const float3x4 m = query.CommittedObjectToWorld3x4();
      const float front = query.CommittedTriangleFrontFace() ? 1 : 0, mirrored = determinant((float3x3)m) < 0 ? 1 : 0;
      if (query.CommittedInstanceIndex() >= environment_instances) {
        result = float4(front, mirrored, -1, 2);
      } else {
        result = float4(front, mirrored, -1, 1);
        const uint instance_id = query.CommittedInstanceID(), geometry = query.CommittedGeometryIndex();
        const uint index = instance_id + geometry, primitive = query.CommittedPrimitiveIndex();
        if ((instance_id & kAlphaNoRecord) == 0 && index < alpha_records && index >= instance_id) {
          const uint slot = Records.Load(index * 8) + primitive;
          if (slot < soup_triangles && slot >= primitive) {
            const float3 v0 = mul(m, float4(asfloat(Soup.Load3(slot * 36)), 1));
            const float3 v1 = mul(m, float4(asfloat(Soup.Load3(slot * 36 + 12)), 1));
            const float3 v2 = mul(m, float4(asfloat(Soup.Load3(slot * 36 + 24)), 1));
            const float3 c = cross(v1 - v0, v2 - v0);
            const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
            result = float4(front, mirrored, dot(c, s.surface - camera) < 0 ? 1 : 0, 1);
          }
        }
      }
    }
  }
  Out.Store4(at, asuint(result));
}

#elif OUR_DEPTH

[numthreads(8, 8, 1)] void OurDepth(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const int2 pixel = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(id.xy);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = normalize(SurfaceAt(pixel, 0.5) - camera);
  ray.TMin = 1.0;  // cm, as the scene's fit's
  ray.TMax = 1e8;
  RayQuery<RAY_FLAG_NONE> query;
  TraceScene(query, ray, 0xFF);
  float device_z = 0;
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    float near_z = 1, far_z = 1e-9;  // reverse Z: 1 the near plane
    for (uint i = 0; i < 80; ++i) {
      const float mid = 0.5 * (near_z + far_z);
      if (length(SurfaceAt(pixel, mid) - camera) > t)
        far_z = mid;
      else
        near_z = mid;
    }
    device_z = 0.5 * (near_z + far_z);
  }
  Out.Store4((id.y * out_pitch + id.x) * 16, asuint(float4(device_z, 0, 0, 0)));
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

#elif ABOVE

static const uint kStatic = 0x02;  // InstanceMask bit of the environment alone (draws.hpp), as the probes'

[numthreads(8, 8, 1)] void Above(uint3 id : SV_DispatchThreadID) {
  if (id.x >= ref_pitch) return;
  const float spacing = asfloat(step);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  RayDesc ray;
  ray.Origin = float3(sky_color.x + id.x * spacing, sky_color.y - id.y * spacing, sky_color.z) + pre;
  ray.Direction = float3(0, 0, (seed & 1) == 0 ? -1 : 1);
  ray.TMin = 0;
  ray.TMax = 1e5;
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  float4 result = float4(-1e9, 0, 0, -1);
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    const float3 n = HitNormal(query, ray.Direction);
    const float z = ray.Origin.z - pre.z + ray.Direction.z * t;
    result = (seed & 2) != 0 ? float4(z, n)
                             : float4(z, (query.CommittedTriangleFrontFace() ? 1 : 0) + (t == masked_t ? 2 : 0), n.z,
                                      float(query.CommittedInstanceIndex()));
  }
  Out.Store4((id.y * ref_pitch + id.x) * 16, asuint(result));
}

#endif
