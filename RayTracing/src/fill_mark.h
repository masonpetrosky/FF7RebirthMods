// What B's alpha tells the game's composite of a surface that we light (fill_light.hlsli writes it, composite_patch.cpp
// has it read): that the light in B is ours, and what to add to it of the artists'. For C++ and HLSL alike.
//
// Their light has one colour for all sides in their bake, and another in the picture: the composite takes that from
// pictures of the surroundings (bake_grid.hlsl, SHOWN), by how bright the bake is against them, and may show a sixtieth
// of what the bake holds. So their part is not in B: the composite gives it what it gives the bake.
//
// The game leaves 1 in B's alpha where it has a bake and 0 elsewhere. Ours is 2 where nothing comes of the artists',
// and above that a number in the bits of the half float: the low five say how large a part of the bake's light theirs
// is, the others how bright that is (its luminance as the bake has it, pre-exposed), both in steps of log2. The first
// in quarters of a stop, of which a third is one, what it is in the open; it only tells how bright the bake was. The
// second in steps of 3%, which pixels and frames share out between them (MarkBetween).
//
// SPDX-License-Identifier: MIT

#ifndef FF7RT_FILL_MARK_H
#define FF7RT_FILL_MARK_H

#ifdef __cplusplus
#include <algorithm>
#include <cmath>
#include <cstdint>
#define FF7RT_FM_UINT constexpr uint32_t
#define FF7RT_FM_FLOAT constexpr float
namespace ff7rt::fill_mark {
#else
#define FF7RT_FM_UINT static const uint
#define FF7RT_FM_FLOAT static const float
#endif

FF7RT_FM_UINT kMarkOurs = 0x4000u;  // the half float 2
FF7RT_FM_UINT kMarkParts = 32u;
FF7RT_FM_UINT kMarkLevels = 480u;  // (the last mark is the largest half there is)
FF7RT_FM_FLOAT kMarkPartSteps = 4.0f;
FF7RT_FM_FLOAT kMarkPartFloor = 7.3349625f;  // log2(3) + 23 / kMarkPartSteps: from 0.006 to 4/3
FF7RT_FM_FLOAT kMarkLevelSteps = 24.0f;
FF7RT_FM_FLOAT kMarkLevelFloor = 14.0f;  // from 0.00006 to 60

#ifdef __cplusplus

// The mark for an artists' part of this luminance (pre-exposed) that is `part` of their bake's, as a half float's bits:
// fill_light.hlsli's MarkOf, at the nearer step. And what one says.
inline uint16_t MarkOf(float light, float part) {
  const float level = std::round((std::log2(std::max(light, 1e-9f)) + kMarkLevelFloor) * kMarkLevelSteps);
  if (!(level >= 0) || !(part > 0)) return static_cast<uint16_t>(kMarkOurs);
  const float of = std::round((std::log2(part) + kMarkPartFloor) * kMarkPartSteps);
  return static_cast<uint16_t>(
      kMarkOurs + static_cast<uint32_t>(std::min(level, static_cast<float>(kMarkLevels - 1))) * kMarkParts +
      static_cast<uint32_t>(std::clamp(of, 0.0f, static_cast<float>(kMarkParts - 1))));
}

struct Mark {
  bool ours = false;
  float light = 0, part = 0;
};
inline Mark ReadMark(uint16_t half) {
  Mark mark;
  mark.ours = half >= kMarkOurs && half < 0x7C00;
  if (!mark.ours || half == kMarkOurs) return mark;
  const uint32_t code = half - kMarkOurs;
  mark.light = std::exp2(static_cast<float>(code / kMarkParts) / kMarkLevelSteps - kMarkLevelFloor);
  mark.part = std::exp2(static_cast<float>(code % kMarkParts) / kMarkPartSteps - kMarkPartFloor);
  return mark;
}

}  // namespace ff7rt::fill_mark
#endif
#undef FF7RT_FM_UINT
#undef FF7RT_FM_FLOAT

#endif
