// The grid of the game's bake (src/bake_grid.h) as bytes: read by tests/bake_grid_test.cpp, made by the tests that
// give our shaders one (src/bake_cells.hlsli has the same on the GPU).
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "bake_grid.h"

namespace ff7rt::test {

struct BakeCell {
  bool filled = false, baked = false;
  float level[6] = {};  // how bright a surface facing +x, +y, +z, -x, -y, -z is there (nits)
  float Toward(const float n[3]) const {
    float sum = 0;
    for (int a = 0; a < 3; ++a) sum += level[n[a] >= 0 ? a : a + 3] * n[a] * n[a];
    return sum;
  }
};

inline size_t BakeCellAt(uint32_t level, const int cell[3]) {
  using namespace bake_grid;
  const auto wrap = [](int v, uint32_t n) { return static_cast<size_t>(static_cast<uint32_t>(v) & (n - 1)); };
  return kGridCellsAt +
         (size_t{level} * kGridCells + (wrap(cell[2], kGridHigh) * kGridWide + wrap(cell[1], kGridWide)) * kGridWide +
          wrap(cell[0], kGridWide)) *
             kGridCellBytes;
}

inline uint32_t BakeCellTag(const int cell[3]) {
  return 0x8000u | (static_cast<uint32_t>(cell[0] >> 7) & 31u) | (static_cast<uint32_t>(cell[1] >> 7) & 31u) << 5 |
         (static_cast<uint32_t>(cell[2] >> 6) & 31u) << 10;
}

inline BakeCell ReadBakeCell(const std::vector<uint8_t>& bytes, uint32_t level, const int cell[3]) {
  uint8_t b[8];
  memcpy(b, bytes.data() + BakeCellAt(level, cell), 8);
  BakeCell c;
  c.filled = (b[6] | uint32_t{b[7]} << 8) == BakeCellTag(cell);
  for (int i = 0; i < 6; ++i) {
    c.baked = c.baked || b[i] != 0;
    c.level[i] = std::exp2((static_cast<float>(b[i]) - 1) * (static_cast<float>(bake_grid::kGridStops) / 254.0f) -
                           static_cast<float>(bake_grid::kGridFloor));
  }
  return c;
}

// A grid round the world's origin, `bake(level, centre in cm, how bright from each side)` said of each of its cells:
// all zeros where there is no bake. `in_open` nits, `cap`, and the shares of a shut and an open place: its header.
template <typename Bake>
std::vector<uint8_t> MakeBakeGrid(float in_open, float cap, float shut, float open, Bake&& bake, float raise = 1,
                                  float up_to = 1) {
  using namespace bake_grid;
  std::vector<uint8_t> bytes(kGridEnd, 0);
  const float header[4] = {in_open, cap, std::log2(shut), std::log2(open)};
  memcpy(bytes.data() + kGridHeaderAt, header, sizeof(header));
  const float raises[2] = {raise, up_to};
  memcpy(bytes.data() + kGridRaiseAt, raises, sizeof(raises));
  const int wide = static_cast<int>(kGridWide / 2), high = static_cast<int>(kGridHigh / 2);
  for (uint32_t level = 0; level < kGridLevels; ++level) {
    const float size = static_cast<float>(level == 0 ? kGridFineCm : kGridCoarseCm);
    for (int z = -high; z < high; ++z)
      for (int y = -wide; y < wide; ++y)
        for (int x = -wide; x < wide; ++x) {
          const int cell[3] = {x, y, z};
          const float centre[3] = {(static_cast<float>(x) + 0.5f) * size, (static_cast<float>(y) + 0.5f) * size,
                                   (static_cast<float>(z) + 0.5f) * size};
          float nits[6] = {};
          bake(level, centre, nits);
          uint8_t b[8];
          for (int i = 0; i < 6; ++i)
            b[i] = !(nits[i] > 0) ? uint8_t{0}
                                  : static_cast<uint8_t>(
                                        std::clamp(std::lround((std::log2(nits[i]) + static_cast<float>(kGridFloor)) *
                                                               (254.0f / static_cast<float>(kGridStops))) +
                                                       1L,
                                                   1L, 255L));
          const uint32_t tag = BakeCellTag(cell);
          b[6] = static_cast<uint8_t>(tag);
          b[7] = static_cast<uint8_t>(tag >> 8);
          memcpy(bytes.data() + BakeCellAt(level, cell), b, 8);
        }
  }
  return bytes;
}

}  // namespace ff7rt::test
