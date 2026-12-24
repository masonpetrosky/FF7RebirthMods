// Shared CPU/GPU contract for probes, bake floor, and SHaRC bounce cache.
// Included by probes.hpp, probes.cpp, probes_common.hlsli, and floor.hlsli so C++ and HLSL cannot drift.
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
FF7RT_PR_CONST kMomentsBytes = 6u * 6u * 16u;
FF7RT_PR_CONST kMaxRays = 256u;
FF7RT_PR_CONST kFixedRays = 32u;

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
FF7RT_PR_CONST kBakeGuided = 32u;

// SHaRC bounce cache slots (State buffer tail).
FF7RT_PR_CONST kBounceSlots = 1u << 20;

// Bake floor grid and compacted worklist dispatch width (floor.hlsli & probes.cpp).
FF7RT_PR_CONST kFloorCells = 64u * 64u * 32u;
// A cell's slots: the environment's floor by the way a surface faces (kFloorBins) and the characters' and props'; a
// cell kFloorCellBytes (its key, then each slot's floor and weight), and each slot's sums of a frame kFloorSumBytes.
FF7RT_PR_CONST kFloorBins = 6u;
FF7RT_PR_CONST kFloorSlots = kFloorBins + 1u;
FF7RT_PR_CONST kFloorCellBytes = 16u + kFloorSlots * 16u;
FF7RT_PR_CONST kFloorSumBytes = 32u;
// Keep the existing 128-byte cell stride. The 2 MiB of fallback values
// follow the sums, before the pixel lists. One float4 per cell.
FF7RT_PR_CONST kFloorMeanAt = 16u + kFloorCells * (kFloorCellBytes + kFloorSlots * kFloorSumBytes);
FF7RT_PR_CONST kFloorBytes = kFloorMeanAt + kFloorCells * 16u;
FF7RT_PR_CONST kPixelExtraGroupsWide = 1024u;

#ifdef __cplusplus
}  // namespace ff7rt::probes
#endif

// Cascade descriptor (48 bytes, exact multiple of 16 bytes for HLSL cbuffer packing).
#define FF7RT_CASCADE_FIELDS  \
  FF7RT_PR_INT3(origin);      \
  float spacing;              \
  FF7RT_PR_UINT first_probe;  \
  FF7RT_PR_UINT update_first; \
  FF7RT_PR_UINT update_count; \
  FF7RT_PR_UINT period;       \
  FF7RT_PR_UINT phase;        \
  FF7RT_PR_INT z_shift;       \
  FF7RT_PR_UINT2(padding);

// ProbeConstants cbuffer layout (256 bytes, one root CBV slot at b2). glow_count: the glow lights in the lamps' upload
// slot (glow_shared.h, glow_lights.hlsli; stage 7 item 6).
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
  FF7RT_PR_UINT glow_count;

#endif
