// The grid of the game's own bake round the camera (bake_grid.hlsl fills it, bake_light.hlsli reads it): its shape and
// where it lies in the sky's buffer (gi.hpp), for C++ and HLSL alike.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_BAKE_GRID_H
#define FF7RT_BAKE_GRID_H

#ifdef __cplusplus
#include <cstdint>
#define FF7RT_BG_CONST constexpr uint32_t
namespace ff7rt::bake_grid {
#else
#define FF7RT_BG_CONST static const uint
#endif

// Two grids of cubic cells, the camera in the middle: cells of 1 m as far as 64 m (32 m up and down), and of 4 m four
// times as far. A cell keeps its place in the buffer as the camera moves (its coordinates modulo the grid's size).
FF7RT_BG_CONST kGridLevels = 2u;
FF7RT_BG_CONST kGridWide = 128u;
FF7RT_BG_CONST kGridHigh = 64u;
FF7RT_BG_CONST kGridFineCm = 100u;
FF7RT_BG_CONST kGridCoarseCm = 400u;
FF7RT_BG_CONST kGridCells = kGridWide * kGridWide * kGridHigh;  // a level's

// A cell's 8 bytes: how bright a surface facing +x, +y, +z, -x, -y and -z is there by the bake, a byte each (0 where
// the game has no bake at all; else its log2 in steps of kGridStops / 254 from 2^-kGridFloor nits), then 16 bits that
// tell which cell of the world it is (0: none yet).
FF7RT_BG_CONST kGridCellBytes = 8u;
FF7RT_BG_CONST kGridFloor = 12u;
FF7RT_BG_CONST kGridStops = 28u;

// Behind the sky level's words (gi.hpp, kLevelBytes), in the buffer every pass of ours already reads: the header,
// written by the sky's level (gi.hlsl), then the cells.
//   float  the light of a white surface in the open under this sun and sky (nits): what makes a place an open one
//   float  how many times the bake's own level the daylight from one side may be, in a place the day does not reach
//          (bake_light.hlsli); 0: no grid this frame
//   float2 the shares of the open's light, log2, at and under which a place is shut off from the day, and from which
//          on it is open to it
FF7RT_BG_CONST kGridHeaderAt = 64u;
FF7RT_BG_CONST kGridHeaderBytes = 16u;
// Then what the bake is from the side the camera looks to (nits), at the camera and 1, 2, 4 ... 64 m ahead at its
// height, a float each: for the log.
FF7RT_BG_CONST kGridAheadAt = 80u;
FF7RT_BG_CONST kGridAhead = 8u;
// And, with the header, how many times the daylight is raised at the most in such a place, where it is shown (1:
// never), and up to how many times the bake's own level there: two floats.
FF7RT_BG_CONST kGridRaiseAt = 112u;
FF7RT_BG_CONST kGridCellsAt = 128u;
FF7RT_BG_CONST kGridEnd = kGridCellsAt + kGridLevels * kGridCells * kGridCellBytes;

// The fill (bake_grid.hlsl): a thread group is a block of 4 x 4 x 4 cells. A frame looks at one block in kGridTurns,
// brings the cells up to date the camera has come to, and does each block afresh every kGridRefresh of its turns (the
// game streams its bakes in and out). At a cut all of them.
FF7RT_BG_CONST kGridBlocks = kGridCells / 64u;  // a level's
FF7RT_BG_CONST kGridTurns = 16u;
FF7RT_BG_CONST kGridRefresh = 16u;
FF7RT_BG_CONST kGridWholeGrid = 1u;  // flags: every block this frame
FF7RT_BG_CONST kGridAfresh = 2u;     // and whatever a cell holds (the game's bakes are others than before)

#ifdef __cplusplus
}  // namespace ff7rt::bake_grid
#endif
#undef FF7RT_BG_CONST

#endif
