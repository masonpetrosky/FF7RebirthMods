// The lamps' world grid (lamps::BuildGrid, src/lamps/lamps.hpp: docs/plan.md, stage 6, "Every lamp, through a grid"): the
// lamps a point's cell lists, read by lamps.hlsli (the rays' hits, and the light beside their own at the pixels) and by
// the direct light (the pixels: direct_light.hlsl). The grid follows the lamps' records in LampsIn: a near one of fine cells
// round the camera, looked in first, and a wide one over every lamp; with no wide one every lamp is listed, in order. The includer declares, before including:
//   ByteAddressBuffer LampsIn;  // lamps::Lamp records, 64 bytes each, then their grid
//   uint lamp_count;            // how many
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LAMP_GRID_HLSLI
#define FF7RT_LAMP_GRID_HLSLI

#include "lamps/lamp_marks.h"
#include "lamps/lamp_pattern.hlsli"

// What a cell lists, in this order: the lamps with no light but the game's, those with one beside it whose own reaches
// the cell too, those of which the added light alone does, and the gone ones, there for their marks.
struct LampLists {
  uint entries;  // where the entries start in LampsIn (0 with no grid: the lamps in order)
  uint first;    // the cell's first
  uint own;      // the lamps whose own light reaches it, from the first on
  uint plain;    // so many of them have no other
  uint lifted;   // the lamps whose light beside their own does, from the `plain`-th on
  uint all;
  bool broad;  // a broad, bright lamp is changing here
};

// The cell of `world` (cm). False where no lamp reaches: no lamps, or past every lamp's sphere.
bool LampCell(float3 world, out LampLists c) {
  c = (LampLists)0;
  if (lamp_count == 0) return false;
  const uint grid = lamp_count * 64;
  // Origin (world), 1 / the cell's size; cells along x, y, z; the entries' start, the cells' words right before them.
  float4 origin = asfloat(LampsIn.Load4(grid + 32));
  uint4 dims = LampsIn.Load4(grid + 48);
  int3 cell = int3(floor((world - origin.xyz) * origin.w));
  if (any(cell < 0) || any(cell >= int3(dims.xyz))) {  // (also with no near grid: no cells)
    origin = asfloat(LampsIn.Load4(grid));
    dims = LampsIn.Load4(grid + 16);
    if (dims.x == 0) {
      c.own = c.plain = c.all = lamp_count;
      return true;
    }
    cell = int3(floor((world - origin.xyz) * origin.w));
    if (any(cell < 0) || any(cell >= int3(dims.xyz))) return false;
  }
  c.entries = grid + dims.w;
  const uint at = (uint(cell.z) * dims.y + uint(cell.y)) * dims.x + uint(cell.x);
  const uint2 list = LampsIn.Load2(c.entries - (dims.x * dims.y * dims.z - at) * 8);
  c.first = list.x & 0xFFFFu;
  c.own = (list.x & ~FF7RT_LAMP_CELL_BROAD) >> FF7RT_LAMP_CELL_OWN_SHIFT;
  c.broad = (list.x & FF7RT_LAMP_CELL_BROAD) != 0;
  c.plain = list.y & FF7RT_LAMP_CELL_MOST;
  c.lifted = (list.y >> FF7RT_LAMP_CELL_LIFTED_SHIFT) & FF7RT_LAMP_CELL_MOST;
  c.all = c.plain + c.lifted + (list.y >> FF7RT_LAMP_CELL_GONE_SHIFT);
  return true;
}

// The lamp (its index) of a cell's k-th entry.
uint LampOfCell(LampLists c, uint k) {
  return c.entries != 0 ? LampsIn.Load(c.entries + (c.first + k) * 4) & 0xFFFFu : k;
}

// How much of the light that its lamps have beside their own the k-th of those has in the cell: the entries hold it summed
// up.
float LiftedShare(LampLists c, uint k) {
  const uint at = c.entries + (c.first + c.plain + k) * 4;
  const uint before = k != 0 ? LampsIn.Load(at - 4) >> 16 : 0;
  return float((LampsIn.Load(at) >> 16) - before) * (1.0 / 65535);
}

// Which of them, `u` from 0 to 1: as often (`chance`) as that. For a cell that has some.
uint LiftedOfCell(LampLists c, float u, out float chance) {
  const uint at = c.entries + (c.first + c.plain) * 4, want = min(uint(u * 65535), 65534u);
  uint low = 0, high = c.lifted - 1;
  [loop] while (low < high) {
    const uint middle = (low + high) >> 1;
    if ((LampsIn.Load(at + middle * 4) >> 16) > want)
      high = middle;
    else
      low = middle + 1;
  }
  chance = LiftedShare(c, low);
  return low;
}

#endif
