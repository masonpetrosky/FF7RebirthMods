// What a place in a room knows of it, for the light that is shown there: by how much the day on each side of a surface is
// raised (bake_light.hlsli), and what the room lacks of light of its own, by which the artists' light lies under ours
// (fill_light.hlsli).
//
// The probes know both. But for a pixel to ask the eight round it, twice, was 900 bytes read for two numbers that hardly
// change in half a metre (0.6 ms in Kalm's inn, 2026-12-27). So the cells between the probes keep the answer: a cell is as
// large as the probes of its cascade stand apart and has eight of them at its corners, and it is worked out again as often
// as they are updated (probes.hlsl, Rooms), by what the bake has in it and what our scene brings to its sides. A surface
// takes it from the cells round it by their nearness, so that no cell's edge shows, and by how much of the day comes to
// each: one that faces half to a window, which brings enough, and half to the ceiling, which brings next to nothing, has
// nearly all its light from the window, and it is raised by hardly more than that (by the plain mean Cloud's arms before
// the window of Kalm's inn were twice as bright as they should be, 2026-12-28).
//
// Include after bake_light.hlsli and before fill_light.hlsli; the includer says how a cell's record is read.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_ROOM_CELLS_HLSLI
#define FF7RT_ROOM_CELLS_HLSLI

static const uint kRoomRings = 3;  // the probes' cascades
float RoomCellCm(uint ring);
// How far a point (world, cm) is in a ring's reach, 0 to 1: it fades into the next over its last cells.
float RoomReach(uint ring, float3 world);
uint4 RoomRecord(uint ring, int3 cell);

// What a cell keeps: how much of the day comes to a surface there that faces along each axis and against it (nits), and
// how much that is raised, 0 to 1 of the stops it may be at the most (DayMostRaise); and how much the room lacks, 0 to 1.
struct RoomCell {
  float3 comes_along, comes_against;
  float3 along, against;
  float lacks;
};
// In four words: by how much three sides a word are raised, a byte each; over the second's what the room lacks, 63rds;
// and over both which cell it is, never 0 (0: a cell that nobody knows of yet). Then what comes to three sides a word, a
// byte each in the bake's steps.
//   Which cell: ten bits in the top of two words. A ring's cells come back in the same place every 32 of them (16 up);
// one eight of those off has the same bits, and by then a cut had them all worked out again.
uint2 RoomTag(int3 cell) {
  const uint3 high = uint3(cell >> int3(5, 5, 4)) & 7u;
  return uint2((high.x | high.y << 3 | (high.z & 3u) << 6) << 24, (2u | high.z >> 2) << 30);
}
bool RoomKnown(uint2 words, int3 cell) { return all((words & uint2(255u << 24, 3u << 30)) == RoomTag(cell)); }
uint4 RoomPack(RoomCell room, int3 cell) {
  const uint3 a = uint3(round(saturate(room.along) * 255)), b = uint3(round(saturate(room.against) * 255));
  const uint3 c = GridCode(room.comes_along), d = GridCode(room.comes_against);
  const uint lacks = uint(round(saturate(room.lacks) * 63));
  return uint4(uint2(a.x | a.y << 8 | a.z << 16, b.x | b.y << 8 | b.z << 16 | lacks << 24) | RoomTag(cell),
               c.x | c.y << 8 | c.z << 16, d.x | d.y << 8 | d.z << 16);
}

// To a cell's sides `weight` of what the day that comes to them is raised by, where the bake has `word` and the room has
// `rest` of the bake's level by other light. None where the game has no bake.
void RoomRaise(uint2 word, float rest, float weight, inout RoomCell room) {
  const float most = log2(max(DayMostRaise().x, 1));
  if (!GridBaked(word) || !(most > 0)) return;
  const float bright = DayBright(word);
  [unroll] for (uint i = 0; i < 3; ++i) {
    const float3 axis = float3(i == 0, i == 1, i == 2);
    const float here = GridLevel(word, axis), there = GridLevel(word, -axis);
    const float2 comes = float2(dot(room.comes_along, axis), dot(room.comes_against, axis));
    room.along += axis * (weight * log2(RaiseOf(here, comes.x, rest, RaisedWithin(here, bright))) / most);
    room.against += axis * (weight * log2(RaiseOf(there, comes.y, rest, RaisedWithin(there, bright))) / most);
  }
}

// What a surface takes of the room it stands in where it is shown: what the day's part of its light is raised by, and what
// the room lacks (0 to 1).
struct RoomAt {
  float raise, lacks;
};
RoomAt NoRoom() {
  RoomAt room;
  room.raise = 1;
  room.lacks = 0;
  return room;
}
// ... at `p` (translated world), facing `normal`. By the cells round it together, each as often as DayPlace would draw it:
// with one drawn at random, as light on its way takes them, every pixel would flicker by a factor, and a floor would show
// its planks, each a little aslant. NoRoom where no cell knows, in the first frames after a cut.
RoomAt RoomRound(float3 p, float3 normal) {
  RoomAt room = NoRoom();
  if (!DayGrid()) return room;
  const float3 world = p - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, squares = normal * normal;
  const bool3 along = normal >= 0;
  const float most = log2(max(DayMostRaise().x, 1));
  float raise = 0, lacks = 0, told = 0;
  [loop] for (uint ring = 0; ring < kRoomRings && told < 0.999; ++ring) {
    const float part = (1 - told) * RoomReach(ring, world);
    if (!(part > 0)) continue;
    const float3 x = world / RoomCellCm(ring) + 0.75 * normal - 0.5;
    const int3 base = int3(floor(x));
    const float3 f = saturate((x - float3(base) - 0.5 * (1 - kDayBlend)) / kDayBlend);
    float comes = 0, shown = 0, ring_lacks = 0, weights = 0;
    [loop] for (uint i = 0; i < 8; ++i) {
      const int3 corner = int3(i & 1, (i >> 1) & 1, i >> 2), cell = base + corner;
      const float3 near = select(corner == 1, f, 1 - f);
      const float weight = near.x * near.y * near.z;
      if (!(weight > 0)) continue;
      const uint4 record = RoomRecord(ring, cell);
      if (!RoomKnown(record.xy, cell)) continue;
      const uint3 sides = (select(along, record.xxx, record.yyy) >> uint3(0, 8, 16)) & 255u;
      const uint3 day = (select(along, record.zzz, record.www) >> uint3(0, 8, 16)) & 255u;
      const float3 by_side = weight * squares * GridNits(day);
      weights += weight;
      comes += dot(by_side, 1);
      shown += dot(by_side, exp2(float3(sides) * (most / 255)));
      ring_lacks += weight * float(record.y >> 24 & 63u);
    }
    if (!(weights > 0)) continue;
    told += part;
    raise += part * log2(shown / comes);
    lacks += part * ring_lacks / weights;
  }
  if (!(told > 0)) return room;
  room.raise = exp2(raise / told);
  room.lacks = lacks / (told * 63);
  return room;
}

// The same in a word, for the passes after the one that worked it out.
uint RoomWord(RoomAt room) { return f32tof16(room.raise) | (f32tof16(room.lacks) << 16); }
RoomAt RoomOfWord(uint word) {
  RoomAt room;
  room.raise = f16tof32(word);
  room.lacks = f16tof32(word >> 16);
  return room;
}

// One of the cells it takes that from in a ring, by three random numbers.
int3 RoomCellAt(uint ring, float3 world, float3 normal, float3 random) {
  return int3(floor(world / RoomCellCm(ring) + 0.75 * normal + DayNear(random) - 0.5));
}

// The rays traced from here on bring the light that a surface shows, as far as it is no mirror.
void DayShow(RoomAt room) { g_day_shown = g_mirror < 1 ? exp2((1 - g_mirror) * log2(room.raise)) : 1; }

#endif
