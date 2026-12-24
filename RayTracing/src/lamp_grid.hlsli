// The lamps' world grid (lamps::BuildGrid, src/lamps.hpp: docs/plan.md, stage 6, "Every lamp, through a grid"): the
// lamps a point's cell lists, read by lamps.hlsli (the rays' hits) and local_shadow.hlsl's ReSTIR DI (the pixels).
// The grid follows the lamps' records in LampsIn; a grid of no cells lists every lamp, in order. The includer
// declares, before including:
//   ByteAddressBuffer LampsIn;  // lamps::Lamp records, 64 bytes each, then their grid
//   uint lamp_count;            // how many
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LAMP_GRID_HLSLI
#define FF7RT_LAMP_GRID_HLSLI

#include "lamp_marks.h"
#include "lamp_pattern.hlsli"

// The cell of `world` (cm): its entries from `first`, `count` of them (`live`: its live lamps alone, a colour above 0,
// listed first (build 45); else every one, the gone ones' marks too) and `entries`, where the entries start in LampsIn
// (0 with no grid: the lamps in order). False where no lamp reaches: no lamps, or past every lamp's sphere.
bool LampCell(float3 world, bool live, out uint first, out uint count, out uint entries) {
  first = 0;
  count = lamp_count;
  entries = 0;
  if (lamp_count == 0) return false;
  const uint grid = lamp_count * 64;
  const float4 origin = asfloat(LampsIn.Load4(grid));  // origin (world), 1 / the cell's size
  const uint4 dims = LampsIn.Load4(grid + 16);          // cells along x, y, z; the entries' start
  if (dims.x == 0) return true;
  const int3 cell = int3(floor((world - origin.xyz) * origin.w));
  if (any(cell < 0) || any(cell >= int3(dims.xyz))) return false;
  const uint2 list = LampsIn.Load2(grid + 32 + ((uint(cell.z) * dims.y + uint(cell.y)) * dims.x + uint(cell.x)) * 8);
  first = list.x;
  count = live ? list.y >> 16 : list.y & 0xFFFF;
  entries = grid + dims.w;
  return true;
}

// The lamp (its index) of a cell's k-th entry, k counted from its `first`.
uint LampOfCell(uint entries, uint first, uint k) {
  return entries != 0 ? LampsIn.Load(entries + (first + k) * 4) : k;
}

#endif
