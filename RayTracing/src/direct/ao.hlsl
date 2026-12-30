// Stage 3: ray-traced ambient occlusion (docs/plan.md, "Stage 3"). Per pixel `ray_count` cosine-weighted rays from the
// depth's surface point (surface_rays.hlsli: lifted off the geometric surface, the R2 sequence over frames) to at most
// the radius (`radius`, or while stage 5's probes light the picture their spacing at the point: RadiusAt); a hit at t
// occludes with weight 1 - (t / radius)^2; the AO is 1 minus the rays' mean weight (1: nothing within the radius). The
// sky is 1. Masked materials keep their holes (alpha.hlsli).
//   Trace (8, 8): the offline test's compute form: per pixel of the view rect a float into Out (sun_shadow.hlsl's
//                 compute bindings: the table t0-t2, the scene and the alpha test's buffers t3-t6, Out u0, View b1).
//                 DETAIL=1 also writes Detail (u1) for the test's checks: SurfaceDetail.
//   AoPS:         the game's form (PIXEL=1, with sun_shadow.hlsl's SunVS; src/direct/screen_pass.cpp): the AO mapped by
//                 1 - strength * (1 - ao), then to the power, into .x of the game's AO texture; and the sections'
//                 albedo as sun_shadow.hlsl's SunPS samples it (section_albedo.hlsli). Where our scene does not fit
//                 the view (scene_fit.hlsl's verdict, u3: the pause menu) it discards, and the game's AO stays.
// The constants b0 space99.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5
Texture2D<float4> GBufferB : register(t2);    // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
#if PIXEL
// Stage 4 (section_albedo.hlsli): the sections' albedo sampled where they are seen.
Texture2D<float4> GBufferC : register(t7);      // the game's sRGB view: the base colour, linear
// And an environment mesh's colour learned where it has no tile (learned_albedo.hlsli).
RWByteAddressBuffer AlbedoRecords : register(u5);
#define LEARN_ENVIRONMENT_ALBEDO 1
RWByteAddressBuffer SectionAlbedo : register(u2);
RWByteAddressBuffer Fit : register(u3);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
#else
RWByteAddressBuffer Out : register(u0);       // Trace: a float a pixel, out_pitch pixels a row
#if DETAIL
RWByteAddressBuffer Detail : register(u1);    // Trace with DETAIL: 16 bytes a pixel (SurfaceDetail)
#endif
#if MARKS
RWByteAddressBuffer Fit : register(u3);       // a test's form with the view's marks (tests/ray_lift.hpp)
#endif
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/direct/screen_pass.cpp, PackConstants
  float normal_bias;    // cm
  float normal_scale;   // per cm of distance from the camera
  uint rays_and_frame;  // rays a pixel (low 15 bits; bit 15 the RR form's white noise), the frame (high 16 bits)
  float radius;         // cm
  uint out_pitch;       // pixels per row in Out (the compute form)
  uint alpha_records;   // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
#if PIXEL
  float strength;       // the map: 1 - strength * (1 - ao), then to the power
  float power;
  uint sample_cell;     // section_albedo.hlsli
  uint section_slots;
#elif DETAIL
  uint first_draw_instance;  // the TLAS's first character or prop instance (the environment's come before it)
  uint3 detail_unused;
#else
  uint4 compute_unused;
#endif
  // While the probes light the picture (stage 5, the probes' build 5): the radius probe_spacing_factor times the
  // spacing of the probe cascades that serve the point (src/indirect/probes.hpp's kSpacing and kDims), blended as the probes'
  // sampling blends their light, so the AO holds the occlusion finer than the probes there and no more; 0: `radius`.
  float probe_spacing_factor;
  float3 probe_spacings;  // cm, the cascades' from the finest
  float3 probe_reach;     // cells each way from the camera (the probes' centre): kDims / 2 - 2
  uint trace_mask;        // low byte: the instances the rays meet, 0 what casts (kCasters), the tests' 0x02 the
                          // environment alone; bits 8-12: a body's rays (surface_rays.hlsli, PassRaysOf); bits
                          // 16-23: hair_light.hlsli's HairLets
  float3 probe_z_shift;   // cells each cascade's lattice stands higher (probes.hpp's kZShift): more reach up, less down
};

#include "lighting/alpha.hlsli"
#include "lighting/scene_rays.hlsli"
#if PIXEL || MARKS
#define FF7RT_PIXEL_MARKS Fit
#endif
#include "lighting/surface_rays.hlsli"
#include "lighting/hair_light.hlsli"
#if PIXEL
#include "geometry/section_albedo.hlsli"
#endif

static const uint kCasters = 0x01;  // InstanceMask bit of what casts (draws.hpp)

// The AO's radius at a surface point (translated world): `radius`, or while the probes light the picture
// probe_spacing_factor times the spacing of the cascades that serve the point: the finest whose reach holds it, fading
// to the next over its last two cells, measured from the camera, as probes.hlsl's ProbesIrradiance takes their light.
// Where the finest alone serves (the near field) it is exactly probe_spacing_factor times its spacing.
float RadiusAt(float3 surface) {
  if (!(probe_spacing_factor > 0)) return radius;
  const float3 offset = surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 away = abs(offset);
  const float spacings[3] = {probe_spacings.x, probe_spacings.y, probe_spacings.z};
  const float shifts[3] = {probe_z_shift.x, probe_z_shift.y, probe_z_shift.z};
  float spacing = 0, taken = 0;
  [unroll] for (uint c = 0; c < 3; ++c) {
    if (taken >= 1) break;
    float3 reach = probe_reach - away / spacings[c];
    reach.z += offset.z >= 0 ? shifts[c] : -shifts[c];
    const float edge = min(min(reach.x, reach.y), reach.z);
    if (edge < 0.5) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    spacing += share * spacings[c];
    taken += share;
  }
  return probe_spacing_factor * (taken > 0 ? spacing / taken : spacings[2]);
}

// AO and diffuse GI are multiplied later. Keep their streams independent:
// reusing a direction correlates the two estimates at contact edges.
// For a pair, take opposite azimuths and complementary squared radii.
// Each ray still has a cosine distribution by itself.
float3 VisibilityRay(SurfaceRays s, uint2 pixel, uint frame, uint i, uint rays) {
  if (rays > 2u) return RayDirectionWhite(s, pixel, frame ^ 0x5EF831D9u, i);
  const uint h = Hash((pixel.x | (pixel.y << 16)) ^ Hash(frame ^ 0x5EF831D9u));
  const float2 u = float2(h >> 8, Hash(h) >> 8) * (1.0 / 16777216.0);
  return RayDirectionOf(s, i == 0 ? u : float2(frac(u.x + 0.5), 1.0 - u.y));
}

// The AO at a pixel of the view rect (1: unoccluded or the sky).
float AmbientOcclusion(uint2 pixel) {
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return 1;  // reverse Z: the sky
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  // The RR form ("Every effect as NVIDIA intends", docs/plan.md): white noise a pixel and frame in place of R2.
  const uint given = rays_and_frame & 0x7FFFu, frame = rays_and_frame >> 16, first = frame * given;
  const bool white = (rays_and_frame & 0x8000u) != 0;
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
  const PassRays own = PassRaysOf(int2(pixel), model, firstbithigh(given), trace_mask);
  const bool powers = white && countbits(given) == 1, net = powers && own.net;
  const uint rays = powers ? 1u << own.log2_n : given;
  const uint met = (trace_mask & 0xFFu) != 0 ? trace_mask & 0xFFu : kCasters;
  const float r = RadiusAt(s.surface);
  float occlusion = 0;
  for (uint i = 0; i < rays; ++i) {
    RayDesc ray;
    ray.Origin = s.origin;
    ray.Direction = net     ? RayDirectionOf(s, UnitPoint(NetPoint(pixel, frame, kNetAo, i, own.log2_n)))
                    : white ? VisibilityRay(s, pixel, frame, i, rays)
                            : RayDirection(s, first + i);
    ray.TMin = s.bias;
    ray.TMax = r;
    float open = 1;
    if (own.body) {
      open = OpenThroughHair(ray, met, HairLets(trace_mask), r);
    } else {
      RayQuery<RAY_FLAG_NONE> query;  // the nearest hit: its distance weighs the occlusion
      TraceScene(query, ray, met, 0);  // from either side: near things shut the place in, whatever is drawn of them
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        const float t = query.CommittedRayT() / r;
        open = saturate(t * t);
      }
    }
    occlusion += 1 - open;
  }
  return 1 - occlusion / max(rays, 1u);
}

#if PIXEL

// With sun_shadow.hlsl's SunVS: a full-screen triangle, clipped to the game's viewport and scissor.
float4 AoPS(float4 position : SV_Position) : SV_Target {
  if (Fit.Load(0) != 0) discard;  // our scene does not fit the view: the game's AO stays
  SampleSection(uint2(position.xy));
  const float ao = AmbientOcclusion(uint2(position.xy));
  const float mapped = saturate(1 - strength * (1 - ao));
  const float v = power == 1 ? mapped : pow(mapped, power);
  return float4(v, v, v, 1);  // the pipeline writes .x only
}

#else

#if DETAIL
static const uint kSkyFlag = 1, kOnDrawFlag = 2, kNearDrawFlag = 4;

// For the offline test's checks (tests/sun_shadow_test.cpp): the pixel's surface point (translated world) and flags:
// the sky; a character or prop is what the camera sees there (a ray from the camera: its nearest hit, within 10 cm of
// the surface, is one); one is within 10 cm of the surface point (32 rays over the whole sphere that see only the
// characters' and props' triangles).
uint4 SurfaceDetail(uint2 pixel) {
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return uint4(0, 0, 0, kSkyFlag);
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  uint flags = 0;
  {
    RayQuery<RAY_FLAG_NONE> query;
    if (TraceCameraTo(query, surface) && query.CommittedInstanceIndex() >= first_draw_instance) flags |= kOnDrawFlag;
  }
  for (uint i = 0; i < 32 && (flags & kNearDrawFlag) == 0; ++i) {
    const float z = 1 - (i + 0.5) / 16.0, r = sqrt(max(0.0, 1 - z * z)), phi = i * 2.39996323;  // a Fibonacci sphere
    RayDesc ray;
    ray.Origin = surface;
    ray.Direction = float3(r * cos(phi), r * sin(phi), z);
    ray.TMin = 0;
    ray.TMax = 10;
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE> query;
    query.TraceRayInline(Scene, kAsDrawn, 0xFF, ray);
    while (query.Proceed())
      if (query.CandidateInstanceIndex() >= first_draw_instance) query.CommitNonOpaqueTriangleHit();
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) flags |= kNearDrawFlag;
  }
  return uint4(asuint(surface), flags);
}
#endif

[numthreads(8, 8, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  Out.Store((id.y * out_pitch + id.x) * 4, asuint(AmbientOcclusion(pixel)));
#if DETAIL
  Detail.Store4((id.y * out_pitch + id.x) * 16, SurfaceDetail(pixel));
#endif
}

#endif
