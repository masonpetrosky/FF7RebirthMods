// Shared CPU/GPU contract for probes and SHaRC bounce cache.
// Included by probes.hpp, probes.cpp and probes_common.hlsli so C++ and HLSL cannot drift.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PROBES_SHARED_H
#define FF7RT_PROBES_SHARED_H

#ifdef __cplusplus
#include <cstdint>

#define FF7RT_PR_INT int32_t
#define FF7RT_PR_INT3(name) int32_t name[3]
#define FF7RT_PR_UINT uint32_t
#define FF7RT_PR_UINT2(name) uint32_t name[2]
#define FF7RT_PR_FLOAT3(name) float name[3]
#define FF7RT_PR_FLOAT4_ARRAY(name, n) float name[n][4]
#define FF7RT_PR_CONST constexpr uint32_t

namespace ff7rt::probes {
#else
#define FF7RT_PR_INT int
#define FF7RT_PR_INT3(name) int3 name
#define FF7RT_PR_UINT uint
#define FF7RT_PR_UINT2(name) uint2 name
#define FF7RT_PR_FLOAT3(name) float3 name
#define FF7RT_PR_FLOAT4_ARRAY(name, n) float4 name[n]
#define FF7RT_PR_CONST static const uint
#endif

// DDGI cascade grid geometry and storage strides.
FF7RT_PR_CONST kCascades = 3u;
FF7RT_PR_CONST kIrradianceSide = 8u;
FF7RT_PR_CONST kIrradianceInside = 6u;
FF7RT_PR_CONST kDistanceSide = 16u;
FF7RT_PR_CONST kDistanceInside = 14u;
FF7RT_PR_CONST kIrradianceBytes = kIrradianceSide * kIrradianceSide * 8u;
FF7RT_PR_CONST kDistanceBytes = kDistanceSide * kDistanceSide * 4u;
FF7RT_PR_CONST kStateBytes = 32u;
FF7RT_PR_CONST kTexelMeanBytes = 32u;  // what a texel of the irradiance maps keeps of its updates (probes.hlsl, Blend)
FF7RT_PR_CONST kMomentsBytes = 6u * 6u * kTexelMeanBytes;
FF7RT_PR_CONST kShapeBytes = 40u;  // a probe's LightShape (light_shape.hlsli), 20 halves
FF7RT_PR_CONST kMaxRays = 256u;
FF7RT_PR_CONST kFixedRays = 32u;
FF7RT_PR_CONST kUpdateRays = 64u;  // what an update has in play: one of more counts for more (probes.hlsl, TakeIn)
// The probes that the picture needs known at once after a cut (probes.hlsl, Asked): as many as this at the most have
// updates of their own (RecordUpdateAsked). The people in it ask 150 to 320.
FF7RT_PR_CONST kAskedMost = 1024u;

// Reflections reuse the signed depth of the surface identified at SampleGI.
// Hit distance occupies the same word once the specular ray has run. This
// flag lives in the otherwise unused output pitch of these two dispatches.
FF7RT_PR_CONST kSharedDepth = 0x80000000u;
// In standalone GI those same spare pitch bits also select the character
// queues and request extra rays for the first two frames of a new shot.
FF7RT_PR_CONST kSplitSkin = 0x40000000u;
FF7RT_PR_CONST kWarmCharacters = 0x20000000u;
FF7RT_PR_CONST kSpecListOffset = 288u;
FF7RT_PR_CONST kSpecHitOffset = 44u;

// ProbeConstants::probe_flags bits.
FF7RT_PR_CONST kOneBounce = 1u;
FF7RT_PR_CONST kAllProbes = 2u;
FF7RT_PR_CONST kShowBehind = 4u;
FF7RT_PR_CONST kShowOff = 8u;
FF7RT_PR_CONST kAdaptive = 16u;
FF7RT_PR_CONST kLevelMap = 32u;          // the level's shadow map is there (sun_map.hlsli)
FF7RT_PR_CONST kCaptureTestsShift = 6u;  // six bits: capture_tests.hlsli
FF7RT_PR_CONST kAskedAlone = 4096u;      // the update is for the probes that Asked listed (kAskedMost)
FF7RT_PR_CONST kLampsLifted = 1u << 21;  // some lamps have a light beside their own (lamp_light.hlsli)
// Bits 13-20: the share of the light one card of a character's hair lets past (hair_light.hpp), in 255ths.
FF7RT_PR_CONST kHairLetsShift = 13u;
FF7RT_PR_CONST kDayPartShift = 22u;  // two bits: DayPart
// What the player multiplies the bounced light by where it is shown (BouncedLight), in the top eight bits: steps of
// 1/32.
FF7RT_PR_CONST kBouncedLevelShift = 24u;
FF7RT_PR_CONST kBouncedLevelSteps = 32u;
// ProbeConstants::responsive: bit 0 the light changes just now, bit 1 it changed a moment ago (kCellsTold), the second
// byte the count of the light's changes, the fourth that of the shots (probes::NewShot).
FF7RT_PR_CONST kShotShift = 24u;
FF7RT_PR_CONST kCellsTold = 2u;
// ProbeConstants::bounce_flags, the third byte: how much of the light that began at a lamp the eye raises as it does
// the day's, in 255ths (day_light.hlsli, EyeLamps).
FF7RT_PR_CONST kEyeLampsShift = 16u;

// SHaRC bounce cache slots (State buffer tail).
FF7RT_PR_CONST kBounceSlots = 1u << 20;
// The slots of the light on what moves (moving_cells.hlsli), and what they and their count take.
FF7RT_PR_CONST kMovingSlots = 1u << 18;
// Two pixels of scenery that share a ray stand twice so many pixels apart (path_indirect.hlsl, PairAt).
FF7RT_PR_CONST kPairEvery = 3;
FF7RT_PR_CONST kMovingBytes = 16u + kMovingSlots * (4u + 4u + 16u + 8u + 4u);
// How far the eye has adjusted to the place, and the sums of the rays that tell it (probes.hlsl, Eye).
FF7RT_PR_CONST kEyeBytes = 16u + 128u;
FF7RT_PR_CONST kEyeRays = 1024u;
// A rank per static slot, a head per slot, prior moving light and bounded
// surface hits (point, normal, previous, static rank or wide moving slot).
FF7RT_PR_CONST kPointCapacity = 1u << 19;
FF7RT_PR_CONST kPointStride = 24u;
FF7RT_PR_CONST kPointBytes = kBounceSlots * 8u + kMovingSlots * 12u + kPointCapacity * kPointStride;
// Four directions per 32 x 32 render pixels, read and write banks. Up to 8192 pixels per axis.
FF7RT_PR_CONST kDaylightSide = 256u;
FF7RT_PR_CONST kDaylightCells = kDaylightSide * kDaylightSide;
FF7RT_PR_CONST kDaylightStride = 32u;
FF7RT_PR_CONST kDaylightBytes = kDaylightCells * kDaylightStride;
// Per 64 x 64 pixels, a four-word CDF and two 512-bit sets of open directions.
FF7RT_PR_CONST kHairGuideSide = 64u;
FF7RT_PR_CONST kHairGuideCells = kHairGuideSide * kHairGuideSide;
FF7RT_PR_CONST kHairGuideStride = 144u;
// Two banks of 512 weights, plus eight sums and 64 subtotals for the published bank.
FF7RT_PR_CONST kHairLightBins = (8u + 64u) * 4u;
FF7RT_PR_CONST kHairLightNext = kHairLightBins + 512u * 4u;
FF7RT_PR_CONST kHairLightStride = kHairLightNext + 512u * 4u;
FF7RT_PR_CONST kHairGuideBytes = kHairGuideCells * (kHairGuideStride + kHairLightStride);

// Thread groups a row of a dispatch over the pixels' lists (pixel_lists.hlsli, probes.cpp).
FF7RT_PR_CONST kPixelExtraGroupsWide = 1024u;

#ifdef __cplusplus
}  // namespace ff7rt::probes
#endif

// Cascade descriptor (48 bytes, exact multiple of 16 bytes for HLSL cbuffer packing). part_first, part_last: the cells
// (x, y, z from the origin, a byte each) whose probes this pass is for, besides those new to theirs; part_last's fourth
// byte 1 where that is not all of them (probes::RecordUpdateAtOnce).
#define FF7RT_CASCADE_FIELDS  \
  FF7RT_PR_INT3(origin);      \
  float spacing;              \
  FF7RT_PR_UINT first_probe;  \
  FF7RT_PR_UINT update_first; \
  FF7RT_PR_UINT update_count; \
  FF7RT_PR_UINT period;       \
  FF7RT_PR_UINT phase;        \
  FF7RT_PR_INT z_shift;       \
  FF7RT_PR_UINT part_first;   \
  FF7RT_PR_UINT part_last;

// ProbeConstants cbuffer layout (256 bytes, one root CBV slot at b2).
#define FF7RT_PROBE_CONSTANTS_FIELDS(CascadeType) \
  CascadeType cascades[3];                        \
  FF7RT_PR_FLOAT4_ARRAY(rotation, 3);             \
  float hysteresis;                               \
  FF7RT_PR_UINT rays;                             \
  FF7RT_PR_UINT updated;                          \
  FF7RT_PR_UINT probe_flags;                      \
  float probe_max_distance;                       \
  FF7RT_PR_FLOAT3(centre);                        \
  float normal_lift;                              \
  float view_lift;                                \
  FF7RT_PR_UINT lamp_count;                       \
  FF7RT_PR_UINT responsive;                       \
  float too_near;                                 \
  float behind_margin;                            \
  FF7RT_PR_UINT bounce_flags;                     \
  float eye_share;

#endif
