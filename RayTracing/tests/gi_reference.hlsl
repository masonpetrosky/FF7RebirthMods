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
//       miss, ended at an opaque back face (inside geometry) or after kPathHits hits, Russian roulette from the third;
//       every ray into the environment alone (as the probes'; the path itself src/path_trace.hlsli's AddPathLight).
//       `samples` paths a dispatch (rays_and_frame's low 16 bits), their light summed into Out.
//   Specular (SPECULAR=1; tests/probes_test.cpp --specular-reference; docs/plan.md, stage 6, "The path tracer's first
//       piece"): the specular light at the reference's pixels, the stage's reference: paths from the pixel's surface
//       in the GGX lobe of its G-buffer (path_trace.hlsli: the game's roughness and F0; G-buffer C, the base colour,
//       as B8G8R8A8 sRGB bytes a pixel of the view rect in GBufferC), each weighted F G2 / G1, a direction below the
//       geometric surface or the shading one ending it, then as Paths; times the multiple-scattering compensation the
//       game multiplies in, with E from ETable (Furnace's quadratures, bilinear) rather than the game's fit. `samples`
//       paths a dispatch, their light summed into Out as Paths'.
//   Furnace (FURNACE=1; probes_test --specular-reference): on a grid of `step` x `step` cells, roughness i / (step - 1)
//       by N.V 0.02 + 0.98 j / (step - 1), GGX's directional albedo with Fresnel 1 (E) three ways: the GGX sampling's
//       mean weight with every ray's light 1 (16 x `samples` a cell), a quadrature (path_trace.hlsli's
//       GgxAlbedoQuadrature, 2048 x 256), and the game's fit: float4 a cell (those three, 0), in rows of roughness.
//   Factor (FACTOR=1; probes_test --reflections): at the reference's pixels the game's specular factor (path_trace.hlsli's
//       GameSpecularFactor: what the composite multiplies R by) from the G-buffer as Specular reads it: float4 a
//       reference pixel (the factor, the roughness), so ours can be shown as the composite would show it.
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
#if PATHS || SPECULAR
ByteAddressBuffer LampsIn : register(t12);  // lamps.hlsli's: the game's lamps
#define PATH_LAMPS 1
#endif
#if SPECULAR || FACTOR
ByteAddressBuffer GBufferC : register(t13);  // the base colour: B8G8R8A8 sRGB bytes a pixel of the view rect
#endif
#if SPECULAR
ByteAddressBuffer ETable : register(t14);    // Furnace's output on its kETableSide x kETableSide grid (its .y, E)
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
#if PATHS || SPECULAR
  uint lamp_count;       // lamps.hlsli's
#endif
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"
#include "gi_light.hlsli"
#if PATHS || SPECULAR
#include "lamps.hlsli"
#endif
#if PATHS || SPECULAR || FURNACE || FACTOR
#include "path_trace.hlsli"
#endif

#if SPECULAR || FACTOR
// The surface at a reference pixel as the composite reads it (its roughness, F0) and N.V: false at the sky.
bool GameSurfaceAt(uint2 offset, out SurfaceRays s, out float roughness, out float3 f0, out float3 v, out float nov) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  roughness = 1;
  f0 = 0;
  v = 0;
  nov = 1;
  if (!(device_z > 0)) {
    s = (SurfaceRays)0;
    return false;
  }
  s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 a = GBufferA.Load(int3(pixel, 0)), b = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(saturate(b.a) * 255)) & 15u;
  const uint c_word = GBufferC.Load((offset.y * rect_size.x + offset.x) * 4);
  float3 base_color;
  [unroll] for (uint c = 0; c < 3; ++c) {
    const float x = float((c_word >> (16 - 8 * c)) & 0xFFu) / 255;  // B8G8R8A8: red the third byte
    base_color[c] = x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4);
  }
  roughness = GameRoughness(b.b, model);
  f0 = GameF0(a.a, b.r, model, base_color);
  v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  nov = max(1e-5, abs(dot(s.normal, v)));
  return true;
}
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

#ifndef PATH_HITS
#define PATH_HITS 6  // the brief's; 16 for the light past the sixth bounce, 1 for one bounce (tests/probes_test.cpp)
#endif
static const uint kPathHits = PATH_HITS;

[numthreads(8, 8, 1)] void Paths(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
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
    AddPathLight(s.origin, s.bias, direction, 2 * z, kPathHits, sky_color, state, sum);
  }
  const uint at = (id.y * ref_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#elif SPECULAR

static const uint kPathHits = 6;
static const uint kETableSide = 64;  // tests/probes_test.cpp's Furnace grid

// E at `roughness` and `nov`, bilinear in Furnace's grid (roughness i / 63, N.V 0.02 + 0.98 j / 63).
float TableE(float roughness, float nov) {
  const float2 f = float2(saturate(roughness), saturate((nov - 0.02) / 0.98)) * (kETableSide - 1);
  const uint2 a = min(uint2(f), kETableSide - 2);
  const float2 t = saturate(f - float2(a));
  const float e00 = asfloat(ETable.Load(((a.y * kETableSide) + a.x) * 16 + 4));
  const float e10 = asfloat(ETable.Load(((a.y * kETableSide) + a.x + 1) * 16 + 4));
  const float e01 = asfloat(ETable.Load((((a.y + 1) * kETableSide) + a.x) * 16 + 4));
  const float e11 = asfloat(ETable.Load((((a.y + 1) * kETableSide) + a.x + 1) * 16 + 4));
  return lerp(lerp(e00, e10, t.x), lerp(e01, e11, t.x), t.y);
}

[numthreads(8, 8, 1)] void Specular(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  SurfaceRays s;
  float roughness, nov;
  float3 f0, v;
  if (!GameSurfaceAt(offset, s, roughness, f0, v, nov)) return;
  const float alpha = max(roughness * roughness, 1e-4);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  const uint samples = rays_and_frame & 0xFFFFu, dispatch = rays_and_frame >> 16;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(dispatch * 0xCB1AB31Fu ^ seed)));
  float3 sum = 0;
  for (uint i = 0; i < samples; ++i) {
    const float2 u = float2(Random(state), Random(state));
    const float3 h_local = SampleGgxVndf(v_local, alpha, u);
    const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
    const float voh = dot(v, h);
    const float3 l = 2 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (!(nol > 0) || !(dot(l, s.geometric) > 0)) continue;  // below the surface: no light, the sample counted
    AddPathLight(s.origin, s.bias, l, GgxSampleWeight(f0, alpha, nov, nol, voh), kPathHits, sky_color, state, sum);
  }
  sum *= MultiScatterCompensation(f0, TableE(roughness, nov));
  const uint at = (id.y * ref_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#elif FACTOR

[numthreads(8, 8, 1)] void Factor(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y) return;
  SurfaceRays s;
  float roughness, nov;
  float3 f0, v;
  if (!GameSurfaceAt(offset, s, roughness, f0, v, nov)) return;
  Out.Store4((id.y * ref_pitch + id.x) * 16, asuint(float4(GameSpecularFactor(f0, roughness, nov), roughness)));
}

#elif FURNACE

[numthreads(8, 8, 1)] void Furnace(uint3 id : SV_DispatchThreadID) {
  if (id.x >= step || id.y >= step) return;
  const float roughness = float(id.x) / max(1u, step - 1), nov = 0.02 + 0.98 * id.y / max(1u, step - 1);
  const float alpha = max(roughness * roughness, 1e-4);
  const float3 v = float3(sqrt(max(0.0, 1 - nov * nov)), 0, nov);
  // kFurnaceRounds x `samples` (65,535 at most: rays_and_frame's 16 bits): at E 0.3 one round's mean is 0.6% noisy.
  static const uint kFurnaceRounds = 16;
  const uint samples = rays_and_frame & 0xFFFFu;
  uint state = Hash(id.x * 0x8DA6B343u ^ Hash(id.y * 0xD8163841u ^ seed));
  float mean = 0;
  for (uint round = 0; round < kFurnaceRounds; ++round) {
    float sum = 0;
    for (uint i = 0; i < samples; ++i) {
      const float2 u = float2(Random(state), Random(state));
      const float3 h = SampleGgxVndf(v, alpha, u);
      const float voh = dot(v, h);
      const float3 l = 2 * voh * h - v;
      if (l.z > 0) sum += GgxSampleWeight(1, alpha, nov, l.z, voh).x;
    }
    mean += sum / max(1u, samples) / kFurnaceRounds;
  }
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  Out.Store4((id.y * step + id.x) * 16, asuint(float4(mean, GgxAlbedoQuadrature(alpha, nov, 2048, 256), e, 0)));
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
