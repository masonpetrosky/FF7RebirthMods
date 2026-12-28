// Stage 5's passes (docs/plan.md, stage 5), at SampleGI's dispatch right after it:
//   Marker (step 1): B as SampleGI wrote it, marked where it is valid.
//   Calibrate (LIGHT=1 CALIBRATE=1), step 2a: the sky. The game has no sky light of its own (no Unreal sky light, no
//          sky atmosphere) and its fallback environment cube is a capture of the town (Kalm: a dark zenith, warm sunlit
//          walls), so the sky is a uniform radiance over the upper hemisphere (gi_light.hlsli) whose colour is the
//          bake's: at every kCalibrationStep-th pixel each way (an eighth of the grid's rows a frame, the pixel in its
//          cell shifted each frame), kCalibrationRays rays (a thread each); where at least 80% of them see the sky, per
//          channel the bake's light there (SampleGI's B, before our light writes it) less ours from the hits, over the
//          share of the hemisphere that sees the sky (SkyShare's mean): one vote per channel into its histogram of log2.
//          The bake's light as the game shows it, that is: what it has stored has one colour for all sides, which under
//          a blue sky is the sand's, and the game's composite sets it right from pictures that are bound there alone. So
//          the votes wait for that dispatch (bake_grid.hlsl, Vote), where its shader is as we know it.
//   Level (LEVEL=1), after Calibrate: once the histograms hold enough votes (gathered over runs: an enclosed view
//          gives few), per channel their median, blended into the sky's colour in log2 by 1 - exp(-t / the time
//          constant), t the seconds since the last update but at most kMostSeconds (the first update takes it whole),
//          and the histograms cleared; until then the colour stays (indoors: none come). So the sky changes over
//          seconds, not as the view turns (session 36: refitted every frame, it followed the surfaces in view), and
//          the few votes of the first update after a long gap do not count for most of it (session 37: after ten
//          seconds without votes, one update moved the sky 63% of the way).
//   Light (LIGHT=1), after Level: our first light without the reuse (step 2a's first build; GiReuse=0). Per pixel
//          `rays` cosine-weighted rays from its surface (surface_rays.hlsli, as the AO's) into the scene, to the
//          scene's end: at a hit its radiance from the sun (gi_light.hlsli), at a miss the sky's. B's colour =
//          PreExposure x their mean (the composite reads B / PreExposure as radiance: the irradiance over pi), its alpha
//          the marker, where SampleGI's is valid; the sky's pixels are left alone.
//   Trace (LIGHT=1 TRACE=1), with the reuse (step 2a build 2, docs/plan.md "Step 2a build 2"): per pixel its surface
//          (its normals and start lift) and one ray as Light's: into Samples, 32 bytes a pixel of the view rect.
//   Reuse (LIGHT=1 REUSE=1), after Trace: each pixel's light from its own sample and its neighbours' (kNeighbours in a
//          5-pixel spiral, turned per pixel every frame, those on its own surface: geometric normals within 25
//          degrees, the neighbour's point on its plane), every sample evaluated for the
//          pixel's own surface and weighted by the balance heuristic over the densities with which each pixel that
//          traced could have reached it (Bekaert et al., "Accelerating path tracing by re-using paths"; the spatial
//          step of ReSTIR GI without reservoirs): sum_j L_j p_own(x_j) / sum_i p_i(x_j), p the per-area density of a
//          hit (the direction's over the distance squared, times the cosine at the hit) or the per-solid-angle density
//          of the sky's direction. Unbiased where the pixels see the same (no visibility ray to the reused hits), with
//          about the variance of the samples' mean: on a moving character, where Ray Reconstruction has no history,
//          a rare bright ray stands out less (session 36's fireflies). Hair reuses hair alone. B as Light writes it.
//   ACCUMULATE=1, the tests' form of Light and Reuse: the mean radiance (not pre-exposed) added into Out, float4 a
//          pixel of the view rect (.w counts the frames), instead of B; and of Trace: every surface pixel, B not read.
//          With COUNT=1, Reuse adds the number of samples each pixel took instead (the tests' view of it).
// They write the game's EnvironmentIrradianceB through the game's own UAV descriptor (u0: our root signature's table
// points at SampleGI's u1), which the patched composite (composite_patch.cpp) takes as the diffuse irradiance where its
// alpha is our marker (above 1.5; SampleGI writes 1 where the probes light the pixel, 0 where they do not).
// SPDX-License-Identifier: MIT

#if LEVEL

#include "bake_grid.h"
#include "mist.h"
#include "sky_level.hlsli"

RWByteAddressBuffer Histogram : register(u0);  // sky RGB, and optionally room RGB + luminance
// float3 the sky's colour (nits), uint its updates, float the seconds since the last update, float3 the room's bright
// bake and what of the sun and the sky a secondary hit gets, float the light of a white surface in the open (nits),
// float the lux of the sun the sky is known by, float the share of its sun that the game takes off the surfaces marked
// for it (kSunTakenAt) (gi.hpp, kLevelBytes); then the bake's grid (bake_grid.h), its header
// ours
RWByteAddressBuffer SkyLevel : register(u1);
cbuffer LevelConstants : register(b0) {
  float3 first_sky;     // before any votes
  float time_constant;  // s: an update moves the colour by 1 - exp(-t / this) of the way in log2
  uint min_votes;       // an update's votes (each channel's count: the same)
  float dt;             // s since the last run
  uint room_bake;       // measure the local bake as well as the open sky
  float sun_lux;
  float day_cap;     // what the bake's grid gives its readers (bake_grid.h, its header): 0 no grid this frame
  float day_shut;    // log2
  float day_open;    // log2
  float day_raise;   // (kGridRaiseAt)
  float day_up_to;
  uint forget;       // a load has led to another place: nothing is known of its sky or its rooms
  float sun_taken;   // (kSunTakenAt)
  float sun_region;  // (kSunRegionAt)
  float fill;        // (kFillAt)
  float fill_dim;    // (kFillDimAt)
  uint arriving;     // the view has come here from far off a moment ago
  uint mist;         // (mist.h, kMistAt)
};

static const float kMostSeconds = 1;  // an update's t at most: it moves the sky at most 9.5% of the way (10 s)

// How much of the day our rays may bring to a place goes by the game's bake there (bake_light.hlsli). Where that cannot
// be had (the game's bakes not bound as we know them), the view is judged as one, by the bake on screen: shut off from
// the day, the sun and the sky at a secondary hit are held under a multiple of that, for what a gap between a cave's
// rocks lets in must not swamp it; open to it, by two shares of its own (gi.hpp, LevelSettings), they come whole.
// A clear sky's colour (nits) over the sun's lux: Kalm's morning, Costa's evening and the flight by day have 0.064 to
// 0.076 in luminance. What we take for the sky indoors until an open view has shown it.
static const float3 kSkyOfSun = float3(0.060, 0.070, 0.105);
// A sun so many times brighter or darker than the one the sky is known by is another time of day: the sky is a clear one
// for it until votes tell, and theirs at once (at kMostSeconds' pace a night's took half a minute to become a day's).
//   A view that draws no sun says nothing of it by that. It does by its bake: where four fifths of what is in view have
// under a kNoDay-th of the light in the open that we know, that day is not here, and its sky is forgotten. (Chapter 11
// cuts from an airfield in the sun, 46,000 nits, to a night in the rain with 0.3. Until 2026-12-25 the hills there, out
// of reach of the bake's grid, lay in the light of the day's sky, over 10 times the picture's white, and the day had the
// night's when it was back. A room by day has a thousandth.) And when the view has just come from far off, votes as
// different as another sun's are taken at once: a night's among lamps, or a day's whose sun is not drawn yet.
static const float kOtherSun = 4;
static const float kNoDay = 1.0 / 8192;

// How far the view is open to the day, 0 to 1, by its bake's share of the light `in_open`. Without a sun there is no
// telling: 0.
float OpenToDay(float bright, float in_open) {
  if (!(sun_lux > 0) || !(bright > 0)) return 0;
  return smoothstep(day_shut, day_open, log2(bright / max(in_open, 1e-6)));
}

// The level under which `share` of a histogram's `total` votes lie.
float PercentileLevel(uint start, uint total, float share) {
  uint run = 0, bin = 0;
  for (; bin < kLevelBins - 1; ++bin) {
    run += Histogram.Load((start + bin) * 4);
    if (run >= share * total) break;
  }
  return LevelOfBin(bin);
}

float3 TowardLog(float3 from, float3 to, float share) {
  return exp2(lerp(log2(max(from, 1e-6)), log2(max(to, 1e-6)), share));
}

float3 MedianLevel(uint start, uint total) {
  const uint half_votes = (total + 1) / 2;
  float3 value;
  [unroll] for (uint c = 0; c < 3; ++c) {
    uint run = 0, bin = 0;
    for (; bin < kLevelBins - 1; ++bin) {
      run += Histogram.Load((start + c * kLevelBins + bin) * 4);
      if (run >= half_votes) break;
    }
    value[c] = LevelOfBin(bin);
  }
  return value;
}

[numthreads(1, 1, 1)] void Level() {
  SkyLevel.Store4(kSunTakenAt, asuint(float4(sun_taken, sun_region, fill, fill_dim)));
  SkyLevel.Store(kMistAt, mist);
  // How bright the game has what is in view. A high percentile allows light arriving from nearby openings without
  // letting one bright spot or emissive surface set the budget for a room.
  uint local = 0;
  if (room_bake) {
    for (uint j = 0; j < kLevelBins; ++j) local += Histogram.Load((kLocalY + j) * 4);
  }
  const float observed = local >= min_votes ? PercentileLevel(kLocalY, local, 0.8) / kRoomScale : 0;
  const float known = SkyLevel.Load(12) == 0 ? 0.0
                                             : asfloat(SkyLevel.Load(36)) / 3.14159265 +
                                                   Luminance(asfloat(SkyLevel.Load3(0)));  // the light in the open
  if (forget != 0 || (!(sun_lux > 0) && observed > 0 && observed < kNoDay * known)) {
    for (uint w = 0; w < 3 * kLevelBins; ++w) Histogram.Store(w * 4, 0);
    SkyLevel.Store4(0, 0);  // (as at the start: no light of ours before the first votes of a room or a sky)
    SkyLevel.Store(20, 0);
    SkyLevel.Store(36, 0);
  }
  uint total = 0;
  for (uint b = 0; b < kLevelBins; ++b) total += Histogram.Load(b * 4);
  float3 sky = asfloat(SkyLevel.Load3(0));
  if (!(sky.x > 0 && sky.y > 0 && sky.z > 0)) sky = first_sky;
  float elapsed = asfloat(SkyLevel.Load(16)) + dt;
  uint previous = SkyLevel.Load(12);
  const float sun_then = asfloat(SkyLevel.Load(36));
  if (room_bake && previous != 0 && sun_lux > 0 &&
      max(sun_lux, sun_then) > kOtherSun * min(sun_lux, sun_then)) {
    previous = kRoomLevel;
    sky = kSkyOfSun * sun_lux;
    SkyLevel.Store(12, previous);
    SkyLevel.Store(36, asuint(sun_lux));
    total = 0;
    for (uint v = 0; v < 3 * kLevelBins; ++v) Histogram.Store(v * 4, 0);
  }
  const uint updates = previous & ~kRoomLevel;
  if (total >= min_votes) {
    const float3 votes_sky = MedianLevel(0, total);
    const float voted = Luminance(votes_sky), before = Luminance(sky);
    const bool other =
        arriving != 0 && !(sun_lux > 0) && max(voted, before) > kOtherSun * min(voted, before);
    const float blend =
        updates == 0 || other ? 1.0 : 1.0 - exp(-min(elapsed, kMostSeconds) / max(time_constant, 1e-3));
    sky = exp2(lerp(log2(sky), log2(votes_sky), blend));
    SkyLevel.Store(12, min(updates + 1, kRoomLevel - 1));
    if (sun_lux > 0 || other) SkyLevel.Store(36, asuint(sun_lux));
    elapsed = 0;
    for (uint d = 0; d < 3 * kLevelBins; ++d) Histogram.Store(d * 4, 0);
  }
  if (room_bake) {
    // Keep a separate measurement even after a real sky fit. A level can use a
    // 70,000 lux sun outdoors AND far underground where a shadow ray through
    // a gap in the streamed geometry would wrongly see that whole sun.
    float bright = asfloat(SkyLevel.Load(20));
    const bool unseen = updates == 0 && total < min_votes;  // no open view yet
    float3 room = 0;
    if (local >= min_votes) {
      room = MedianLevel(kRoomOffset, local) / kRoomScale;
      const float blend = 1.0 - exp(-max(dt, 1.0/240.0) / (observed < bright ? 0.12 : 0.45));
      bright = bright > 0 ? exp2(lerp(log2(bright), log2(observed), blend)) : observed;
      for (uint k = 0; k < 4 * kLevelBins; ++k) Histogram.Store((kRoomOffset + k) * 4, 0);
    }
    if (local >= min_votes && unseen) {
      // By the sun a clear sky, which the ceilings below hold to the room as they do one that was seen: what a room
      // looks like is not to depend on where the game started. It stays where a view draws no sun. If none ever did,
      // the room's own light, by its votes; one that far off is a cut's from one room into another: there at once.
      if (sun_lux > 0) {
        sky = kSkyOfSun * sun_lux;
        SkyLevel.Store(36, asuint(sun_lux));
      } else if (sun_then == 0) {
        const float apart = Luminance(sky) / max(Luminance(room), 1e-6);
        const bool at_once = previous == 0 || apart > 64 || apart < 1.0 / 64;
        sky = TowardLog(sky, room, at_once ? 1.0 : 1.0 - exp(-min(elapsed, 0.15) / 1.5));
      }
      SkyLevel.Store(12, kRoomLevel);
      elapsed = 0;
    }
    // Without the grid: ceilings on the light injected at secondary hits and on diffuse escapes alone, the primary sun,
    // its shadows and the captured reflections as they are. The fitted sky itself stays in the first three words.
    const float in_open = sun_lux / 3.14159265 + Luminance(sky);  // the light in the open
    const float day = day_cap > 0 || !(bright > 0) ? 1 : OpenToDay(bright, in_open);
    const float sun_gain = TowardLog(saturate(128 * bright / max(sun_lux, 1e-6)), 1, day).x;
    const float sky_gain = TowardLog(saturate(16 * bright / max(Luminance(sky), 1e-6)), 1, day).x;
    SkyLevel.Store4(20, asuint(float4(bright, sun_gain, sky_gain, in_open)));
    SkyLevel.Store4(kGridHeaderAt, asuint(float4(in_open, day_cap, day_shut, day_open)));
    SkyLevel.Store2(kGridRaiseAt, asuint(float2(day_raise, day_up_to)));
  }
  SkyLevel.Store3(0, asuint(sky));
  SkyLevel.Store(16, asuint(elapsed));
}

#elif LIGHT

#include "view_layout.h"
#include "sky_level.hlsli"

Texture2D<float> Depth : register(t0);       // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);   // world normal * 0.5 + 0.5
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
RWByteAddressBuffer Fit : register(u4);        // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
#endif
#if TRACE || REUSE
RWByteAddressBuffer Samples : register(u3);  // Trace's records, samples_pitch a row of the view rect (below)
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/gi.cpp, LightInputs
#include "light_constants.hlsli"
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

#if TRACE || REUSE

// A pixel's record, 32 bytes: its surface as its rays leave it (16 bytes; Reuse reads it for every neighbour looked
// at), then the sample of its ray (16 bytes; read for those taken).
static const uint kRecordBytes = 32;
static const uint kSurfaceFlag = 1;  // a surface whose light is ours (not the sky; SampleGI's B valid there)
static const uint kHairFlag = 2;     // hair: it reuses hair alone, hair it alone

struct Surface {
  float3 normal;     // the shading normal (surface_rays.hlsli), translated world
  float3 geometric;  // the geometric normal
  float bias;        // the start's lift off the surface (cm)
  uint flags;
};

struct Sample {
  float3 direction;   // the ray's
  float t;            // where it hit along it (cm); -1 the sky
  float3 hit_normal;  // the hit's normal (HitNormal), facing the ray
  float3 radiance;    // the hit's radiance toward the ray's start (nits)
};

// Unit vectors in 32 bits: octahedral, 16 bits a coordinate.
uint OctEncode(float3 n) {
  n /= abs(n.x) + abs(n.y) + abs(n.z);
  float2 e = n.xy;
  if (n.z < 0) e = (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);
  const uint2 q = uint2(round(clamp(e, -1, 1) * 32767 + 32767));
  return q.x | (q.y << 16);
}

float3 OctDecode(uint u) {
  const float2 e = (float2(u & 0xFFFFu, u >> 16) - 32767) / 32767;
  float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
  const float t = saturate(-n.z);
  n.x += n.x >= 0 ? -t : t;
  n.y += n.y >= 0 ? -t : t;
  return normalize(n);
}

// Radiance in 32 bits: three 9-bit mantissas and a shared exponent (DXGI's R9G9B9E5_SHAREDEXP; to 65,408 nits).
uint PackRgb9e5(float3 rgb) {
  rgb = clamp(rgb, 0, 65408.0);
  const float largest = max(max(rgb.r, rgb.g), max(rgb.b, 1.0 / 65536));
  int exponent = max(-16, int(floor(log2(largest)))) + 16;  // biased by 15, plus one
  float unit = exp2(float(exponent - 24));
  if (floor(largest / unit + 0.5) >= 512) {
    unit *= 2;
    ++exponent;
  }
  const uint3 m = uint3(min(floor(rgb / unit + 0.5), 511.0));
  return m.r | (m.g << 9) | (m.b << 18) | (uint(exponent) << 27);
}

float3 UnpackRgb9e5(uint v) {
  return float3(v & 511u, (v >> 9) & 511u, (v >> 18) & 511u) * exp2(float(v >> 27) - 24);
}

#if TRACE
void StoreRecord(uint index, Surface surface, Sample sample) {
  Samples.Store4(index * kRecordBytes, uint4(OctEncode(surface.normal), OctEncode(surface.geometric),
                                             asuint(surface.bias), surface.flags));
  Samples.Store4(index * kRecordBytes + 16, uint4(OctEncode(sample.direction), asuint(sample.t),
                                                  OctEncode(sample.hit_normal), PackRgb9e5(sample.radiance)));
}
#endif

Surface LoadSurface(uint index) {
  const uint4 a = Samples.Load4(index * kRecordBytes);
  Surface s;
  s.normal = OctDecode(a.x);
  s.geometric = OctDecode(a.y);
  s.bias = asfloat(a.z);
  s.flags = a.w;
  return s;
}

Sample LoadSample(uint index) {
  const uint4 b = Samples.Load4(index * kRecordBytes + 16);
  Sample s;
  s.direction = OctDecode(b.x);
  s.t = asfloat(b.y);
  s.hit_normal = OctDecode(b.z);
  s.radiance = UnpackRgb9e5(b.w);
  return s;
}

#endif  // TRACE || REUSE

#if CALIBRATE

groupshared float4 g_rays[kCalibrationRays];  // a ray's hit radiance (.rgb) or the sky's share where it missed (.a)

// A grid pixel a thread group, a ray a thread (64 rays in one thread left the GPU idle: 1.2 ms a run on Kalm): every
// kCalibrationStep-th pixel each way, the grid's rows an eighth a frame (each once in kCalibrateEvery frames), the
// cells' pixel shifted each frame (over kCalibrationStep^2 frames every pixel).
[numthreads(64, 1, 1)] void Calibrate(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint frame = rays_and_frame >> 16;
  const uint shift = Hash(frame) % (kCalibrationStep * kCalibrationStep);
  const uint2 cell = uint2(group.x, group.y * kCalibrateEvery + frame % kCalibrateEvery);
  const uint2 offset = cell * kCalibrationStep + uint2(shift % kCalibrationStep, shift / kCalibrationStep);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  // Where our scene does not fit the view (scene_fit.hlsl: the pause menu), no votes: its bake is not our scene's.
  bool valid = offset.x < rect_size.x && offset.y < rect_size.y && Fit.Load(0) == 0;
  const float device_z = valid ? Depth.Load(int3(pixel, 0)) : 0;
  const float4 b = valid ? EnvironmentIrradianceB[pixel] : 0;
  valid = valid && device_z > 0 && b.a != 0;  // the same for the whole group
  float4 ray_light = 0;
  if (valid) {
    const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    RayDesc ray;
    ray.Origin = s.origin;
    ray.Direction = RayDirection(s, frame * kCalibrationRays + thread);
    ray.TMin = s.bias;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;  // the nearest hit
    TraceScene(query, ray, kGiCasters);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      const float3 hit = ray.Origin + ray.Direction * query.CommittedRayT();
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      ray_light.rgb = HitRadiance(query, ray.Direction, hit, normal_bias + normal_scale * length(hit - camera));
    } else {
      ray_light.a = SkyShare(ray.Direction);
    }
  }
  g_rays[thread] = ray_light;
  GroupMemoryBarrierWithGroupSync();
  if (thread != 0) return;
  const bool at_composite = (rays_and_frame & 0x4000u) != 0;
  const uint record = VoteAt(group.xy);
  if (at_composite) Histogram.Store(record + 12, kNoVote);
  if (!valid) return;
  if ((rays_and_frame & 0x8000u) != 0 && b.a > 0.0 && b.a < 1.5 && pre_exposure > 0) {
    const float3 room = b.rgb / pre_exposure;
    if (all(room >= 0) && all(room < 60000) && any(room > 0)) {
      uint old;
      const uint y_bin = BinOfLevel(max(1e-6, kRoomScale * Luminance(room)));
      Histogram.InterlockedAdd((kLocalY + y_bin) * 4, 1, old);
      [unroll] for (uint c = 0; c < 3; ++c) {
        const uint bin = BinOfLevel(max(1e-6, kRoomScale * room[c]));
        Histogram.InterlockedAdd((kRoomOffset + c * kLevelBins + bin) * 4, 1, old);
      }
    }
  }
  float3 hits = 0;
  float sky = 0;
  uint missed = 0;
  for (uint i = 0; i < kCalibrationRays; ++i) {
    hits += g_rays[i].rgb;
    sky += g_rays[i].a;
    missed += g_rays[i].a > 0 ? 1 : 0;
  }
  hits /= kCalibrationRays;
  sky /= kCalibrationRays;
  if (missed * 5 < kCalibrationRays * 4 || !(sky > 0)) return;  // under 80% of the rays see the sky
  if (!at_composite) return CastVote(Histogram, b.rgb / pre_exposure, hits, sky);
  Histogram.Store4(record, uint4(asuint(b.rgb / pre_exposure), pixel.x | pixel.y << 16));
  Histogram.Store4(record + 16, uint4(asuint(hits), asuint(sky)));
}

#elif TRACE

[numthreads(8, 8, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  Surface surface;
  surface.normal = surface.geometric = float3(0, 0, 1);
  surface.bias = 0;
  surface.flags = 0;
  Sample sample;
  sample.direction = sample.hit_normal = float3(0, 0, 1);
  sample.t = -1;
  sample.radiance = 0;
  const float device_z = Depth.Load(int3(pixel, 0));
#if ACCUMULATE
  const bool ours = device_z > 0;
#else
  const bool ours = device_z > 0 && EnvironmentIrradianceB[pixel].a != 0;
#endif
  if (ours) {
    const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    surface.normal = s.normal;
    surface.geometric = s.geometric;
    surface.bias = s.bias;
    surface.flags = kSurfaceFlag | (s.hair ? kHairFlag : 0);
    // One ray of the pixel's sequence a frame, as Light's.
    RayDesc ray;
    ray.Origin = s.origin;
    ray.Direction = RayDirection(s, rays_and_frame >> 16);
    ray.TMin = s.bias;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;  // the nearest hit
    TraceScene(query, ray, kGiCasters);
    sample.direction = ray.Direction;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      sample.t = query.CommittedRayT();
      const float3 hit = ray.Origin + ray.Direction * sample.t;
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      sample.radiance = HitRadiance(query, ray.Direction, hit, normal_bias + normal_scale * length(hit - camera),
                                    sample.hit_normal);
    }
  }
  StoreRecord(id.y * samples_pitch + id.x, surface, sample);
}

#elif REUSE

static const uint kNeighbours = 8;
// The neighbours' offsets (pixels) before each pixel's own turn: a golden-angle spiral in a 5-pixel disc
// (radius 5 sqrt((k + 0.5) / 8), angle k 2.39996323).
static const float2 kSpiral[kNeighbours] = {
    float2(1.250000, 0.000000),   float2(-1.596450, 1.462479), float2(0.244362, -2.784383),
    float2(2.012222, 2.624588),   float2(-3.692676, -0.653182), float2(3.498025, -2.225157),
    float2(-1.170021, 4.352419),  float2(-2.231357, -4.296341),
};
static const float kReuseCosine = 0.906;  // a neighbour's geometric normal within 25 degrees of the pixel's
// A neighbour's point off the pixel's plane by at most this share of their distance apart, plus kPlaneCm, plus
// kPlanePerCm of the camera's distance (two points of one smooth surface whose normals differ by 25 degrees: 0.21).
// (Relaxed to 45 degrees and 0.5 the pixels taking all 9 samples went from 49% to 56% on Kalm, but one frame's error
// at the 99.9th percentile only from 0.70x to 0.68x one ray's: the pixels left with few are foliage and silhouettes.)
static const float kPlaneSlope = 0.25, kPlaneCm = 0.5, kPlanePerCm = 0.001;

// A pixel as one of the reuse's sampling sources: where its rays start and how they spread.
struct RaySource {
  float3 origin;     // the rays' start: the surface lifted along the geometric normal
  float3 normal;     // the shading normal: the cosine's axis
  float3 geometric;  // the geometric normal: rays never go below its plane (mirrored above it)
};

RaySource RaySourceOf(float3 surface_point, Surface s) {
  RaySource t;
  t.origin = surface_point + s.geometric * s.bias;
  t.normal = s.normal;
  t.geometric = s.geometric;
  return t;
}

// The density (times pi) with which the source's rays go in direction w: cosine-weighted around the shading normal,
// mirrored above the geometric surface (surface_rays.hlsli, RayDirection).
float DirectionDensity(RaySource t, float3 w) {
  const float above = dot(w, t.geometric);
  if (!(above > 0)) return 0;
  return max(0.0, dot(t.normal, w)) + max(0.0, dot(t.normal, w - 2 * above * t.geometric));
}

// The density (times pi) with which the source's rays reach a sample: a hit at x with normal m per area (the
// direction's density over the distance squared, times the cosine at the hit), or the sky's direction x per solid
// angle.
float SampleDensity(RaySource t, bool sky, float3 x, float3 m) {
  if (sky) return DirectionDensity(t, x);
  const float3 d = x - t.origin;
  const float d2 = dot(d, d);
  if (!(d2 > 0)) return 0;
  const float3 w = d * rsqrt(d2);
  return DirectionDensity(t, w) * abs(dot(m, w)) / d2;
}

[numthreads(8, 8, 1)] void Reuse(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 rect_min = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const uint2 pixel = rect_min + id.xy;
  const uint own_index = id.y * samples_pitch + id.x;
  const Surface own_surface = LoadSurface(own_index);
  if ((own_surface.flags & kSurfaceFlag) == 0) return;  // the sky, or not ours (SampleGI's B invalid)
  const float3 sky_color = sky_on != 0 ? asfloat(SkyLevelIn.Load3(0)) : 0;
  // The pixel's own sample (the canonical one).
  const Sample own_sample = LoadSample(own_index);
  const bool own_sky = own_sample.t < 0;
  const float3 own_light = own_sky ? SkyShare(own_sample.direction) * sky_color : own_sample.radiance;
  const float3 own_point = SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0)));
  const RaySource own = RaySourceOf(own_point, own_surface);
  const float tolerance =
      kPlaneCm + kPlanePerCm * length(own_point - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  // The spiral turned by the pixel's own angle each frame (one rotation, not a sine and cosine a neighbour).
  const uint frame = rays_and_frame >> 16;
  float turn_sin, turn_cos;
  sincos(float(Hash(Hash(id.x * 0x9E3779B9u ^ id.y) ^ (frame * 0x632BE5ABu)) >> 8) * (6.28318531 / 16777216.0),
         turn_sin, turn_cos);
  // First the neighbours on the pixel's surface (hair if it is, facing the same way, their point on its plane): their
  // count weighs each. Their points and records' indices kept for the second pass.
  float3 points[kNeighbours];
  uint indices[kNeighbours];
  uint taken = 0, neighbours = 0;
  [unroll] for (uint k = 0; k < kNeighbours; ++k) {
    const float2 o = kSpiral[k];
    const int2 q = int2(id.xy) + int2(round(float2(turn_cos * o.x - turn_sin * o.y, turn_sin * o.x + turn_cos * o.y)));
    points[k] = own_point;
    indices[k] = own_index;
    if (all(q >= 0) && all(q < int2(rect_size))) {
      const uint index = uint(q.y) * samples_pitch + uint(q.x);
      const Surface s = LoadSurface(index);
      if ((s.flags & (kSurfaceFlag | kHairFlag)) == (own_surface.flags & (kSurfaceFlag | kHairFlag)) &&
          dot(s.geometric, own.geometric) >= kReuseCosine) {
        const float3 neighbour_point = SurfaceAt(int2(rect_min) + q, Depth.Load(int3(int2(rect_min) + q, 0)));
        const float3 apart = neighbour_point - own_point;
        if (abs(dot(apart, own.geometric)) <= kPlaneSlope * length(apart) + tolerance) {
          points[k] = neighbour_point;
          indices[k] = index;
          taken |= 1u << k;
          ++neighbours;
        }
      }
    }
  }
  float3 estimate = own_light;
  if (neighbours > 0) {
    // Pairwise MIS (Bitterli's, with the canonical technique the pixel's own): each neighbour i's weight of a sample
    // x is p_i(x) / (p_own(x) + n p_i(x)), n the neighbours taken, the pixel's own 1 less their sum, so the weights
    // sum to 1 everywhere (unbiased) and are 1 / (n + 1) each where every source samples alike (the samples' mean).
    // Each neighbour costs three densities, not a density of every source per sample (the balance heuristic's
    // (n + 1)^2: 1.5 ms on Kalm). The pixel's sample: own light x (1 - sum_i m_i); neighbour i's: L_i p_own(x_i) /
    // (p_own(x_i) + n p_i(x_i)).
    const float3 own_x = own_sky ? own_sample.direction : own.origin + own_sample.direction * own_sample.t;
    const float own_at_own = SampleDensity(own, own_sky, own_x, own_sample.hit_normal);
    const float n = neighbours;
    float others_at_own = 0;  // sum_i m_i(own_x)
    float3 from_neighbours = 0;
    [unroll] for (uint k = 0; k < kNeighbours; ++k) {
      if ((taken & (1u << k)) == 0) continue;
      const RaySource source = RaySourceOf(points[k], LoadSurface(indices[k]));
      const float at_own = SampleDensity(source, own_sky, own_x, own_sample.hit_normal);
      if (own_at_own + n * at_own > 0) others_at_own += at_own / (own_at_own + n * at_own);
      const Sample s = LoadSample(indices[k]);
      const bool sky = s.t < 0;
      const float3 x = sky ? s.direction : source.origin + s.direction * s.t;
      const float mine = SampleDensity(own, sky, x, s.hit_normal), theirs = SampleDensity(source, sky, x, s.hit_normal);
      if (mine + n * theirs > 0)
        from_neighbours += (sky ? SkyShare(s.direction) * sky_color : s.radiance) * (mine / (mine + n * theirs));
    }
    estimate = own_light * max(0.0, 1 - others_at_own) + from_neighbours;
  }
#if ACCUMULATE
  const uint at_out = (id.y * out_pitch + id.x) * 16;
#if COUNT
  // The tests' view of the reuse: how many samples each pixel took (its own and its neighbours').
  Out.Store4(at_out, asuint(asfloat(Out.Load4(at_out)) + float4(neighbours + 1, 0, 0, 1)));
#else
  Out.Store4(at_out, asuint(asfloat(Out.Load4(at_out)) + float4(estimate, 1)));
#endif
#else
  EnvironmentIrradianceB[pixel] = float4(estimate * pre_exposure, 2);
#endif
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

#endif  // CALIBRATE, TRACE, REUSE, Light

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
