// The game's mist round the camera as a grid our rays can ask (mist.hlsl fills it, mist.hlsli reads it): its shape and
// where it lies in the sky's buffer (gi.hpp), for C++ and HLSL alike.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_MIST_H
#define FF7RT_MIST_H

#include "direct/sun_map.h"

#ifdef __cplusplus
#include <cstdint>
#define FF7RT_MIST_CONST constexpr uint32_t
namespace ff7rt::mist {
using sun_map::kSunMapEnd;
#else
#define FF7RT_MIST_CONST static const uint
#endif

// Two grids of cubic cells, the camera in the middle: cells of 2 m as far as 64 m (32 m up and down), and of 8 m four
// times as far; the game's own mist ends 200 m off. A cell keeps its place in the buffer as the camera moves.
FF7RT_MIST_CONST kMistLevels = 2u;
FF7RT_MIST_CONST kMistWide = 64u;
FF7RT_MIST_CONST kMistHigh = 32u;
FF7RT_MIST_CONST kMistFineCm = 200u;
FF7RT_MIST_CONST kMistCoarseCm = 800u;
FF7RT_MIST_CONST kMistCells = kMistWide * kMistWide * kMistHigh;  // a level's

// A cell's 8 bytes: the light a metre of its mist sends on (nits, RGB9E5), how much a metre of it takes from what is
// behind (natural log, a half), and 16 bits that tell which cell of the world it is (0: none yet).
FF7RT_MIST_CONST kMistCellBytes = 8u;

// Behind the level's shadow map, in the buffer every pass of ours already reads: a word, 1 while there is mist to go by
// (the sky's level writes it, gi.hlsl), then the cells.
FF7RT_MIST_CONST kMistAt = kSunMapEnd;
FF7RT_MIST_CONST kMistCellsAt = kMistAt + 64u;
FF7RT_MIST_CONST kMistEnd = kMistCellsAt + kMistLevels * kMistCells * kMistCellBytes;

// The fill (mist.hlsl): flags. A cell the camera sees takes a part of what is there now; with kMistAtOnce (a camera
// cut) all of it; with kMistAfresh (another place or another time of day) what the camera does not see is forgotten.
FF7RT_MIST_CONST kMistAtOnce = 1u;
FF7RT_MIST_CONST kMistAfresh = 2u;

#ifdef __cplusplus
}  // namespace ff7rt::mist
#else

float MistCellCm(uint level) {
  return level == 0 ? float(kMistFineCm) : float(kMistCoarseCm);
}

uint MistAddress(uint level, int3 cell) {
  const uint3 at = uint3(cell) & uint3(kMistWide - 1u, kMistWide - 1u, kMistHigh - 1u);
  return kMistCellsAt + (level * kMistCells + (at.z * kMistWide + at.y) * kMistWide + at.x) * kMistCellBytes;
}

// Which of the world's cells that share a place it is, never 0.
uint MistTag(int3 cell) {
  const uint3 high = uint3(cell >> int3(6, 6, 5)) & 31u;
  return 0x8000u | high.x | high.y << 5 | high.z << 10;
}

#endif
#undef FF7RT_MIST_CONST

#endif
