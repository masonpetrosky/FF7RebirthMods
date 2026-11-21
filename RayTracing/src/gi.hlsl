// Stage 5's passes (docs/plan.md, stage 5), at SampleGI's dispatch right after it:
//   Marker (step 1): B as SampleGI wrote it, marked where it is valid.
//   Calibrate (LIGHT=1 CALIBRATE=1), step 2a: the sky. The game has no sky light of its own (no Unreal sky light, no
//          sky atmosphere) and its fallback environment cube is a capture of the town (Kalm: a dark zenith, warm sunlit
//          walls), so the sky is a uniform radiance over the upper hemisphere (gi_light.hlsli) whose colour is the
//          bake's: at every kCalibrationStep-th pixel each way (shifted each frame), kCalibrationRays rays; where at
//          least 80% of them see the sky, per channel the bake's light there (SampleGI's B, before Light writes it)
//          less ours from the hits, over the share of the hemisphere that sees the sky (SkyShare's mean): one vote per
//          channel into its histogram of log2.
//   Level (LEVEL=1), after Calibrate: once the histograms hold enough votes (gathered over frames: an enclosed view
//          gives few), per channel their median, blended into the sky's colour in log2 (the first update takes it
//          whole), and the histograms cleared; until then the colour stays (indoors: none come).
//   Light (LIGHT=1), after Level: our first light. Per pixel `rays` cosine-weighted rays from its surface
//          (surface_rays.hlsli, as the AO's) into the scene, to the scene's end: at a hit its radiance from the sun
//          (gi_light.hlsli), at a miss the sky's. B's colour = PreExposure x their mean (the composite reads B /
//          PreExposure as radiance: the irradiance over pi), its alpha the marker, where SampleGI's is valid; the sky's
//          pixels are left alone. ACCUMULATE=1, the tests' form: the mean radiance (not pre-exposed) added into Out,
//          float4 a pixel of the view rect (.w counts the frames), instead of B.
// They write the game's EnvironmentIrradianceB through the game's own UAV descriptor (u0: our root signature's table
// points at SampleGI's u1), which the patched composite (composite_patch.cpp) takes as the diffuse irradiance where its
// alpha is our marker (above 1.5; SampleGI writes 1 where the probes light the pixel, 0 where they do not).
// SPDX-License-Identifier: MIT

#if LEVEL

#include "sky_level.hlsli"

RWByteAddressBuffer Histogram : register(u0);  // 3 x kLevelBins uints
RWByteAddressBuffer SkyLevel : register(u1);   // float3 the sky's colour (nits), uint its updates
cbuffer LevelConstants : register(b0) {
  float3 first_sky;   // before any votes
  float blend;        // an update's share in log2
  uint min_votes;     // an update's votes (each channel's count: the same)
};

[numthreads(1, 1, 1)] void Level() {
  uint total = 0;
  for (uint b = 0; b < kLevelBins; ++b) total += Histogram.Load(b * 4);
  float3 sky = asfloat(SkyLevel.Load3(0));
  if (!(sky.x > 0 && sky.y > 0 && sky.z > 0)) sky = first_sky;
  if (total >= min_votes) {
    const uint half_votes = (total + 1) / 2;
    float3 votes_sky;
    [unroll] for (uint c = 0; c < 3; ++c) {
      uint run = 0, bin = 0;
      for (; bin < kLevelBins - 1; ++bin) {
        run += Histogram.Load((c * kLevelBins + bin) * 4);
        if (run >= half_votes) break;
      }
      votes_sky[c] = LevelOfBin(bin);
    }
    const uint updates = SkyLevel.Load(12);
    sky = updates == 0 ? votes_sky : exp2(lerp(log2(sky), log2(votes_sky), blend));
    SkyLevel.Store(12, updates + 1);
    for (uint d = 0; d < 3 * kLevelBins; ++d) Histogram.Store(d * 4, 0);
  }
  SkyLevel.Store3(0, asuint(sky));
}

#elif LIGHT

#include "view_layout.h"
#include "sky_level.hlsli"

Texture2D<float> Depth : register(t0);       // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);   // world normal * 0.5 + 0.5 (hair: its tangent)
Texture2D<float4> GBufferB : register(t2);   // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);    // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
ByteAddressBuffer AlbedoRecords : register(t7);  // albedo.hlsli
ByteAddressBuffer AlbedoTiles : register(t8);
ByteAddressBuffer SectionAlbedo : register(t9);
ByteAddressBuffer Soup : register(t10);      // gi_light.hlsli
ByteAddressBuffer SkyLevelIn : register(t11);  // Level's: float3 the sky's colour (nits)
#if ACCUMULATE
RWByteAddressBuffer Out : register(u1);      // float4 a pixel of the view rect, out_pitch pixels a row
#else
RWTexture2D<float4> EnvironmentIrradianceB : register(u0);
#endif
#if CALIBRATE
RWByteAddressBuffer Histogram : register(u2);  // Level's
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/gi.cpp, LightInputs
  float normal_bias;     // cm, as the AO's
  float normal_scale;    // per cm of distance from the camera
  uint rays_and_frame;   // rays a pixel (low 16 bits), the frame (high 16 bits: the sequence's start)
  uint out_pitch;        // pixels per row in Out (the tests' form)
  uint alpha_records;    // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint albedo_tiles;     // albedo.hlsli's
  uint section_slots;
  uint environment_instances;  // gi_light.hlsli's
  uint soup_triangles;
  float pre_exposure;    // View_PreExposure
  float3 sun_color;      // lux
  float sky_on;          // 1: the sky lights; 0: it is black
  float3 to_sun;         // normalized
  float max_distance;    // cm: a ray's end
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"
#include "gi_light.hlsli"

// A pixel's rays `first` to `first + rays - 1`: the mean radiance (nits) of those that hit, the mean of the sky's share
// (SkyShare) of those that miss, and how many missed; false for the sky's pixels.
bool PixelRays(uint2 pixel, uint first, uint rays, out float3 hits, out float sky, out uint missed) {
  hits = 0;
  sky = 0;
  missed = 0;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;  // reverse Z: the sky
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  for (uint i = 0; i < rays; ++i) {
    RayDesc ray;
    ray.Origin = s.origin;
    ray.Direction = RayDirection(s, first + i);
    ray.TMin = s.bias;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;  // the nearest hit
    TraceScene(query, ray, kGiCasters);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      const float3 hit = ray.Origin + ray.Direction * query.CommittedRayT();
      hits += HitRadiance(query, ray.Direction, hit, normal_bias + normal_scale * length(hit - camera));
    } else {
      ++missed;
      sky += SkyShare(ray.Direction);
    }
  }
  hits /= max(rays, 1u);
  sky /= max(rays, 1u);
  return true;
}

#if CALIBRATE

// Every kCalibrationStep-th pixel each way, the grid shifted each frame (over kCalibrationStep^2 frames every pixel).
[numthreads(8, 8, 1)] void Calibrate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint frame = rays_and_frame >> 16;
  const uint shift = Hash(frame) % (kCalibrationStep * kCalibrationStep);
  const uint2 offset = id.xy * kCalibrationStep + uint2(shift % kCalibrationStep, shift / kCalibrationStep);
  if (offset.x >= rect_size.x || offset.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float4 b = EnvironmentIrradianceB[pixel];
  float3 hits;
  float sky;
  uint missed;
  if (b.a == 0 || !PixelRays(pixel, frame * kCalibrationRays, kCalibrationRays, hits, sky, missed)) return;
  if (missed * 5 < kCalibrationRays * 4 || !(sky > 0)) return;  // under 80% of the rays see the sky
  const float3 level = (b.rgb / pre_exposure - hits) / sky;
  if (!(level.x > 0 && level.y > 0 && level.z > 0)) return;
  uint ignored;
  [unroll] for (uint c = 0; c < 3; ++c) Histogram.InterlockedAdd((c * kLevelBins + BinOfLevel(level[c])) * 4, 1, ignored);
}

#else

[numthreads(8, 8, 1)] void Light(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint rays = rays_and_frame & 0xFFFFu, first = (rays_and_frame >> 16) * rays;
  const float3 sky_color = sky_on != 0 ? asfloat(SkyLevelIn.Load3(0)) : 0;
  float3 hits;
  float sky;
  uint missed;
#if ACCUMULATE
  if (!PixelRays(pixel, first, rays, hits, sky, missed)) return;
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(hits + sky * sky_color, 1)));
#else
  const float4 b = EnvironmentIrradianceB[pixel];
  if (b.a == 0 || !PixelRays(pixel, first, rays, hits, sky, missed)) return;
  EnvironmentIrradianceB[pixel] = float4((hits + sky * sky_color) * pre_exposure, 2);
#endif
}

#endif  // CALIBRATE

#else

RWTexture2D<float4> EnvironmentIrradianceB : register(u0);

// The first check in game: B as SampleGI wrote it, marked where it is valid, so the composite takes the bake's light as
// SampleGI evaluates it without the composite's AO, multi-bounce factor and steering toward its own probe terms.
[numthreads(8, 8, 1)] void Marker(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  EnvironmentIrradianceB.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  float4 b = EnvironmentIrradianceB[id.xy];
  if (b.a == 0) return;
  b.a = 2;
  EnvironmentIrradianceB[id.xy] = b;
}

#endif
