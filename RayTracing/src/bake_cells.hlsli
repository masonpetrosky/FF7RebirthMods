// Where a cell of the bake's grid lies (bake_grid.h), for the pass that fills it (bake_grid.hlsl) and for what reads it
// (bake_light.hlsli).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_BAKE_CELLS_HLSLI
#define FF7RT_BAKE_CELLS_HLSLI

#include "bake_grid.h"

float GridCellCm(uint level) { return level == 0 ? float(kGridFineCm) : float(kGridCoarseCm); }

uint GridAddress(uint level, int3 cell) {
  const uint3 at = uint3(cell) & uint3(kGridWide - 1u, kGridWide - 1u, kGridHigh - 1u);
  return kGridCellsAt + (level * kGridCells + (at.z * kGridWide + at.y) * kGridWide + at.x) * kGridCellBytes;
}

// Which of the world's cells that share a place it is, never 0: they come back every 32 grids (4 km of the fine one).
uint GridTag(int3 cell) {
  const uint3 high = uint3(cell >> int3(7, 7, 6)) & 31u;
  return 0x8000u | high.x | high.y << 5 | high.z << 10;
}

// Whether the game has a bake in a cell (where it has none is outside of every place it lit), and how bright a surface
// there is that faces `d` (nits).
bool GridBaked(uint2 cell) { return (cell.x | (cell.y & 0xFFFFu)) != 0; }
float GridLevel(uint2 cell, float3 d) {
  const uint3 plus = uint3(cell.x, cell.x >> 8, cell.x >> 16) & 255u;
  const uint3 minus = uint3(cell.x >> 24, cell.y & 255u, (cell.y >> 8) & 255u);
  const float3 code = float3(select(d >= 0, plus, minus));
  return dot(exp2((code - 1) * (kGridStops / 254.0) - kGridFloor), d * d);
}

#endif
