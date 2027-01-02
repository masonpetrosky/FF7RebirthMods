// What the probes, reflections, water, and PathIndirect shaders share (src/indirect/probes.hlsl, src/indirect/path_indirect.hlsl,
// src/water/reflections.hlsl, src/water/water_reflect.hlsl): the bindings of the probes' root signature (src/indirect/probes.cpp),
// their constants, a probe's state and maps, and the cascades' irradiance at a point.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PROBES_COMMON_HLSLI
#define FF7RT_PROBES_COMMON_HLSLI

#include "indirect/probes_shared.h"
#include "gpu/view_layout.h"
#include "atmosphere/sky_level.hlsli"

Texture2D<float> Depth : register(t0);       // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);   // world normal * 0.5 + 0.5 (hair: surface_rays.hlsli)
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
ByteAddressBuffer LampsIn : register(t12);     // lamps.hlsli's: the game's lamps, lamp_count of them
// The passes of the characters' diffuse light take what lies past their rays' reach by its shape (far_light.hlsli).
#define FAR_LIGHT (PATH_INDIRECT_CHAR || GATHER_CACHED)
#if BOUNCE_EMISSIVE
Texture2D<float2> Velocity : register(t13);
#elif FAR_LIGHT
Texture2D<float4> GBufferD : register(t13);  // hair: which way is out of the head (without it, G-buffer A)
#endif
#if ACCUMULATE || PROBE_PIXEL || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR || PATH_ADDED
RWByteAddressBuffer Out : register(u1);      // float4 a pixel of the view rect, out_pitch pixels a row (or reflections buffer)
#endif
#if !ACCUMULATE && (PROBE_SAMPLE || PROBE_PIXEL || PROBE_PIXEL_EXTRA || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR || PATH_ADDED || BOUNCE_EMISSIVE)
RWTexture2D<float4> EnvironmentIrradianceB : register(u0);
#endif
RWByteAddressBuffer Rays : register(u4);        // the updated probes' rays: float4 (radiance, signed distance)
RWByteAddressBuffer Irradiance : register(u5);  // a probe's 8 x 8 texels, half4 each
RWByteAddressBuffer Distance : register(u6);    // a probe's 16 x 16 texels, half2 each (in spacings)
RWByteAddressBuffer State : register(u7);       // a probe's ProbeState, 32 bytes
RWByteAddressBuffer Fit : register(u8);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
RWByteAddressBuffer WorkBuf : register(u9);  // shared work buffer (probes/PathIndirect: pixel_lists.hlsli; reflections: history, lists)

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/indirect/gi.cpp, LightInputs
#include "lighting/light_constants.hlsli"
};

// A cascade and ProbeConstants (shared layout in probes_shared.h).
struct Cascade {
  FF7RT_CASCADE_FIELDS
};
cbuffer ProbeConstants : register(b2) {
  FF7RT_PROBE_CONSTANTS_FIELDS(Cascade)
};

#include "lighting/alpha.hlsli"
#include "lighting/albedo.hlsli"
#include "lighting/scene_rays.hlsli"
#define FF7RT_PIXEL_MARKS Fit
#include "lighting/surface_rays.hlsli"
// A test's picture of our light by where it began (the toggle `day`, 2 and 3): 0 all, 1 the day's alone, 2 all but the
// day's.
uint DayPart() { return (probe_flags >> kDayPartShift) & 3u; }
// The player's own lift of the bounced light where it is shown (1: as traced).
float BouncedLevel() { return float(probe_flags >> kBouncedLevelShift) / kBouncedLevelSteps; }
float3 BounceSky() { return asfloat(SkyLevelIn.Load3(0)); }
float3 BounceSun() { return sun_color; }

static const uint kStatic = 0x02;           // InstanceMask bit of the environment alone (draws.hpp)
static const uint kDynamic = 0x04;          // InstanceMask bit of the characters and props alone (draws.hpp)

#include "lighting/day_light.hlsli"
// The sun on a surface facing `normal` (E / pi, nits), if a ray from there finds it: 0 where none is worth tracing.
float3 SunToward(float3 normal) {
  const float facing = dot(normal, to_sun);
  return facing > 0 ? BounceSun() * (facing / kPi) : 0;
}
#include "direct/sun_map.hlsli"
#include "atmosphere/mist.hlsli"
#include "indirect/gi_light.hlsli"
#include "lamps/lamps.hlsli"

static const int3 kDims = int3(32, 32, 16);
// Every probe's irradiance map (probes.hpp's kProbes of them), then each probe's texels' moments.
static const uint kTexelMoments = kCascades * uint(kDims.x * kDims.y * kDims.z) * kIrradianceBytes;
// And after those the shape of each probe's light (light_shape.hlsli; Blend writes it).
static const uint kLightShapes = kTexelMoments + kCascades * uint(kDims.x * kDims.y * kDims.z) * kMomentsBytes;
// The bounce cache's health block (128 B after its cells' watches: probes.hpp's kBounceBytes, probes::Health):
// a frame's counts of what feeds the environment's light, stamped and cleared by BounceBegin and copied back at the
// next frame's RecordBounceCache, so a run whose environment whitens names the source in the log (2026-12-11: a
// hall run's environment rose 1.17x a frame to the display's peak, its characters as they were; docs/recon.md).
static const uint kHealthAt = kCascades * uint(kDims.x * kDims.y * kDims.z) * kStateBytes + kBounceSlots * 64 + 16;
static const uint kHealthStamp = 0, kHealthCells = 1, kHealthCellsJumped = 2, kHealthCellMost = 3,
                  kHealthDirectMost = 4, kHealthBouncedMost = 5, kHealthUnfinite = 6, kHealthVisited = 7,
                  kHealthInjected = 8, kHealthInjectedCapped = 9, kHealthPixels = 10, kHealthPixelsBright = 11,
                  kHealthMoving = 12,  // the cells of what moves that were lit
                  kHealthTold = 14, kHealthFound = 15,  // cells whose light changes (bounce_watch.hlsli)
                  kHealthPixelMost = 13, kHealthEmissionMost = 19,
                  kHealthPreExposure = 20, kHealthPixelSum = 21, kHealthLampsMost = 25,
                  kHealthEye = 26,  // three words (EyeSettle)
                  kHealthPoints = 29, kHealthPointLimit = 30,
                  kHealthFields = 32;
// After it the probes that Asked lists: how many, a bit for every probe there is, the list.
static const uint kPerCascade = uint(kDims.x * kDims.y * kDims.z);
static const uint kAskedAt = kHealthAt + kHealthFields * 4, kAskedMarksAt = kAskedAt + 16,
                  kAskedListAt = kAskedMarksAt + kCascades * kPerCascade / 8;
// And behind the light on what moves how far the eye has adjusted (probes.hlsl, Eye): float how many times the day's light
// is shown, float EyeEnclosed's, float the mean of what it sees over the picture's white (log2), uint 1 once it is known;
// then the sums of the rays all round.
static const uint kEyeAt = kAskedListAt + kAskedMost * 4 + kMovingBytes, kEyeSumsAt = kEyeAt + 16;
static const uint kDaylightAt = kEyeAt + kEyeBytes + kPointBytes;
static const uint kHairGuideAt = kDaylightAt + kDaylightBytes;
static const uint kHairLightAt = kHairGuideAt + kHairGuideCells * kHairGuideStride;
// How many times stronger the day's light is shown than it is, for eyes that have adjusted to the place (1: as it is;
// less where they have closed).
float EyeAdjusted() { return State.Load(kEyeAt + 12) != 0 ? max(asfloat(State.Load(kEyeAt)), 1e-3) : 1; }
// How much of the day that the probes have where the camera is its rays found there, 0 to 1. The probes know nothing of
// what moves: inside something under way, the cabin of a plane, they stand in the day outside, and this is little.
float EyeEnclosed() { return State.Load(kEyeAt + 12) != 0 ? asfloat(State.Load(kEyeAt + 4)) : 1; }

// Shared declarations above, then the implementation in dependency order.
#include "indirect/probe_diagnostics.hlsli"
#include "indirect/probe_storage.hlsli"
#include "indirect/probe_cascades.hlsli"
#include "indirect/probe_sampling.hlsli"
#include "indirect/probe_ray_helpers.hlsli"
#include "indirect/probe_cached_gather.hlsli"
#include "indirect/probe_gather.hlsli"

#endif  // FF7RT_PROBES_COMMON_HLSLI
