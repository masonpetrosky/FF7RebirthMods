// CPU allocation, dispatch and packed samples_pitch flags shared with HLSL.
// SPDX-License-Identifier: MIT
#pragma once

#ifdef __cplusplus
#include <cstdint>
namespace ff7rt::reflections {
#define FF7RT_REFLECT_CONST inline constexpr uint32_t
#else
#define FF7RT_REFLECT_CONST static const uint
#endif

FF7RT_REFLECT_CONST kRayGroupsWide = 1024;
FF7RT_REFLECT_CONST kPreviousViewAt = 16;
FF7RT_REFLECT_CONST kMotionAt = kPreviousViewAt + 128;
FF7RT_REFLECT_CONST kListStride = 4;
FF7RT_REFLECT_CONST kReflectionSampleStride = 8;
FF7RT_REFLECT_CONST kReflectionHistoryStride = 16;
FF7RT_REFLECT_CONST kReflectionHoldStride = 4;
FF7RT_REFLECT_CONST kReflectionHitStride = 4;

FF7RT_REFLECT_CONST kReflectCharacters = 1u << 7;
FF7RT_REFLECT_CONST kReflectFresh = 1u << 26;
FF7RT_REFLECT_CONST kReflectSky = 1u << 27;
FF7RT_REFLECT_CONST kFilterTargetShift = 28;
FF7RT_REFLECT_CONST kReflectVelocity = 1u << 31;

#undef FF7RT_REFLECT_CONST
#ifdef __cplusplus
}  // namespace ff7rt::reflections
#endif
