// The game's shadow map of the whole level, copied round the camera (sun_map.hlsl fills it, sun_map.hlsli reads it):
// its shape and where it lies in the sky's buffer (gi.hpp), for C++ and HLSL alike.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SUN_MAP_H
#define FF7RT_SUN_MAP_H

#include "bake_grid.h"

#ifdef __cplusplus
#include <cstdint>
#define FF7RT_SM_CONST constexpr uint32_t
namespace ff7rt::sun_map {
using bake_grid::kGridEnd;
#else
#define FF7RT_SM_CONST static const uint
#endif

// The game's own: tiles of 102.4 m a side, 256 x 256 depths each, so a texel is 40 cm.
FF7RT_SM_CONST kSunMapTileLog2 = 8u;

// Ours: three levels of 1024 x 1024 texels with the camera in the middle, of 40 cm, 1.6 m and 6.4 m: as far as 205 m,
// 819 m and 3.3 km from it. A texel keeps its place as the camera moves (its coordinates modulo the level's size); they
// are filled, and stored, in blocks of 16 x 16.
FF7RT_SM_CONST kSunMapLevels = 3u;
FF7RT_SM_CONST kSunMapCoarserLog2 = 2u;  // a level's texel against the finer level's
FF7RT_SM_CONST kSunMapWide = 1024u;
FF7RT_SM_CONST kSunMapBlock = 16u;
FF7RT_SM_CONST kSunMapBlocks = kSunMapWide / kSunMapBlock;  // a level's side

// Behind the bake's grid, in the buffer every pass of ours already reads: the header,
//   float4 x 3  what takes a place of the world (cm) to the finest level's texels, x and y, and to how far along the
//               light's way it is (cm)
//   int2        the block of the finest level the camera is in
//   float2      how far from the camera the map begins to count (cm), and one over the way until it counts in full
// then the texels, a float each: how far along its way the light may come there (cm; kSunMapOpen: nothing in the way).
FF7RT_SM_CONST kSunMapAt = kGridEnd;
FF7RT_SM_CONST kSunMapTexelsAt = kSunMapAt + 64u;
FF7RT_SM_CONST kSunMapEnd = kSunMapTexelsAt + kSunMapLevels * kSunMapWide * kSunMapWide * 4u;

#ifdef __cplusplus
constexpr float kSunMapOpen = 1e9f;
}  // namespace ff7rt::sun_map
#else
static const float kSunMapOpen = 1e9;

// Where a level's texel lies in the buffer.
uint SunMapTexelAt(uint level, int2 texel) {
  const uint2 t = uint2(texel) & (kSunMapWide - 1u), block = t / kSunMapBlock, inner = t % kSunMapBlock;
  const uint in_block = inner.y * kSunMapBlock + inner.x;
  return kSunMapTexelsAt + 4u * (level * kSunMapWide * kSunMapWide +
                                 (block.y * kSunMapBlocks + block.x) * kSunMapBlock * kSunMapBlock + in_block);
}
#endif
#undef FF7RT_SM_CONST

#endif
