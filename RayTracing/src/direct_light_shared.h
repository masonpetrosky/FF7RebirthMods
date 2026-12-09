// Shared CPU/GPU contract for DirectLightPT (included by both src/direct_light.cpp and src/direct_light.hlsl).
// Keeps flag bits, history stride, and Constants cbuffer field order in one place so C++ and HLSL cannot drift.
// SPDX-License-Identifier: MIT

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

FF7RT_DL_CONST kFlagSoftLamp = 1u << 0;
FF7RT_DL_CONST kFlagSoftSun = 1u << 1;
FF7RT_DL_CONST kFlagTemporal = 1u << 2;
FF7RT_DL_CONST kFlagVelocity = 1u << 3;
FF7RT_DL_CONST kFlagRemap = 1u << 4;
FF7RT_DL_CONST kFlagHasSun = 1u << 5;
FF7RT_DL_CONST kFlagFresh = 1u << 6;
FF7RT_DL_CONST kFlagNoPermute = 1u << 7;
FF7RT_DL_CONST kFlagSunOnly = 1u << 8;
FF7RT_DL_CONST kFlagNoSsao = 1u << 9;
FF7RT_DL_CONST kFlagNoGlossyRis = 1u << 10;
FF7RT_DL_CONST kFlagCheckPrevFit = 1u << 11;
FF7RT_DL_CONST kFlagCut = 1u << 12;  // tests: a camera cut on demand, no pixel reads its history this frame
// Bits 16-23: path tracing's test switches (the add-on's g_pt_debug, 0 in play).
FF7RT_DL_CONST kTestBitsShift = 16u;

FF7RT_DL_CONST kHistoryEntryBytes = 20u;
FF7RT_DL_CONST kFitPrevVerdictWord = 52u;  // matches scene_fit::kPrevVerdictAt

// Constant buffer layout (192 bytes; sun_rows starts at byte 80, 16-byte aligned in both C++ and HLSL).
#define FF7RT_DIRECT_LIGHT_CONSTANTS_FIELDS \
  float normal_bias;                        \
  float normal_scale;                       \
  float light_bias;                         \
  float hair_bias;                          \
  FF7RT_DL_UINT alpha_records;              \
  FF7RT_DL_UINT alpha_uv_slots;             \
  FF7RT_DL_UINT alpha_mask_slots;           \
  FF7RT_DL_UINT flags;                      \
  FF7RT_DL_UINT frame;                      \
  FF7RT_DL_UINT lamp_count;                 \
  FF7RT_DL_UINT di_candidates;              \
  FF7RT_DL_UINT width;                      \
  FF7RT_DL_UINT height;                     \
  FF7RT_DL_UINT history_stride_bytes;       \
  float di_m_cap;                           \
  float lamp_clearance;                     \
  float pre_exposure;                       \
  FF7RT_DL_UINT prev_lamp_count;            \
  FF7RT_DL_UINT test_accumulate;            \
  FF7RT_DL_UINT pad0;                       \
  FF7RT_DL_FLOAT4_ARRAY(sun_rows, 7);

#endif
