// Shared CPU/GPU contract for DirectLightPT (included by both src/direct/direct_light.cpp and
// src/direct/direct_light.hlsl). Keeps flag bits and Constants cbuffer field order in one place so C++ and HLSL cannot
// drift. SPDX-License-Identifier: MIT

#ifndef FF7RT_DIRECT_LIGHT_SHARED_H
#define FF7RT_DIRECT_LIGHT_SHARED_H

#ifdef __cplusplus
#include <cstdint>
#define FF7RT_DL_UINT uint32_t
#define FF7RT_DL_CONST constexpr uint32_t
#define FF7RT_DL_FLOAT4_ARRAY(name, n) float name[(n) * 4]
#else
#define FF7RT_DL_UINT uint
#define FF7RT_DL_CONST static const uint
#define FF7RT_DL_FLOAT4_ARRAY(name, n) float4 name[n]
#endif

// A place with this few lamps asks its four strongest by a ray each, and the others by one.
FF7RT_DL_CONST kFewLamps = 8u;

FF7RT_DL_CONST kFlagSoftLamp = 1u << 0;
FF7RT_DL_CONST kFlagSoftSun = 1u << 1;
FF7RT_DL_CONST kFlagVelocity = 1u << 2;
FF7RT_DL_CONST kFlagRemap = 1u << 3;
FF7RT_DL_CONST kFlagHasSun = 1u << 4;
FF7RT_DL_CONST kFlagFresh = 1u << 5;  // ours did not run the frame before: nothing it left is read
FF7RT_DL_CONST kFlagSunOnly = 1u << 6;
FF7RT_DL_CONST kFlagNoSsao = 1u << 7;
FF7RT_DL_CONST kFlagCheckPrevFit = 1u << 8;
FF7RT_DL_CONST kFlagCut = 1u << 9;         // a new shot's first frame: the same
FF7RT_DL_CONST kFlagSunScaled = 1u << 10;  // the View has what the game scales its sun by (sun_scale.hlsli)
FF7RT_DL_CONST kFlagLevelMap = 1u << 11;   // the level's shadow map is there (sun_map.hlsli)
// Bits 16-23: path tracing's test switches (the add-on's g_pt_debug, 0 in play).
FF7RT_DL_CONST kTestBitsShift = 16u;
// Bits 24-25: who takes a pair of rays to each of its two strongest lamps (surface_rays.hlsli, BodyRaysLog2).
FF7RT_DL_CONST kPairsShift = 24u;

// What the pass keeps (State): the last view (128 bytes); then planes of plane_bytes, 4 bytes a pixel: the lamps each
// pixel saw this frame (two), and how far from the camera it was, this frame and the last (one each); then the tiles'
// lists of lamps, the last frame's and this one's (direct_guide.hlsli).
FF7RT_DL_CONST kStateView = 128u;
FF7RT_DL_CONST kSeenPlane = 0u;
FF7RT_DL_CONST kDistancePlane = 2u;
FF7RT_DL_CONST kStatePlanes = 4u;
FF7RT_DL_CONST kGuideEntries = 16u;
FF7RT_DL_CONST kGuideTileBytes = kGuideEntries * 4u;
FF7RT_DL_CONST kGuideLife = 8u;            // the frames an entry stays on after it was last seen
FF7RT_DL_CONST kFitPrevVerdictWord = 52u;  // matches scene_fit::kPrevVerdictAt

// Constant buffer layout (192 bytes; sun_rows starts at byte 80, 16-byte aligned in both C++ and HLSL).
#define FF7RT_DIRECT_LIGHT_CONSTANTS_FIELDS \
  float normal_bias;                        \
  float normal_scale;                       \
  float light_bias;                         \
  FF7RT_DL_UINT hair;                       \
  FF7RT_DL_UINT alpha_records;              \
  FF7RT_DL_UINT alpha_uv_slots;             \
  FF7RT_DL_UINT alpha_mask_slots;           \
  FF7RT_DL_UINT flags;                      \
  FF7RT_DL_UINT frame;                      \
  FF7RT_DL_UINT lamp_count;                 \
  FF7RT_DL_UINT width;                      \
  FF7RT_DL_UINT height;                     \
  FF7RT_DL_UINT plane_bytes;                \
  float lamp_clearance;                     \
  float pre_exposure;                       \
  FF7RT_DL_UINT prev_lamp_count;            \
  FF7RT_DL_UINT test_accumulate;            \
  FF7RT_DL_UINT first_mover;                \
  FF7RT_DL_UINT unused0;                    \
  FF7RT_DL_UINT unused1;                    \
  FF7RT_DL_FLOAT4_ARRAY(sun_rows, 7);

#endif
