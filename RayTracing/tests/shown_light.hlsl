// What a surface shows of the bounced light (src/fill_light.hlsli), for tests/shown_light.hpp's cases; and the numbers
// its rays are drawn by (src/sobol.hlsli) against the loop they stand for.
// SPDX-License-Identifier: MIT

#include "game_surface.hlsli"
#include "sky_level.hlsli"
#include "sobol.hlsli"
#include "view_layout.h"

struct Case {
  float4 bake;     // B as it was
  float3 ours;
  float material;  // G-buffer B's alpha
  float open;
  float level;     // the player's lift
  float roughness;
  float distance;  // a ray's
  float lacks;     // what the room round it lacks of the least
};
ByteAddressBuffer SkyLevelIn : register(t0);
StructuredBuffer<Case> Cases : register(t1);
RWStructuredBuffer<float4> Answers : register(u0);  // the light shown; the lobe, how open a ray is, the numbers right,
                                                    // what a room with `open` nits lacks where the bake has `level`

static const float3 to_sun = float3(0, 0, 1);
static float4 ViewRows[FF7RT_VIEW_ROWS];
static float g_level;
uint DayPart() { return 0; }
float BouncedLevel() { return g_level; }
float Random(inout uint state) { return 0; }

#include "bake_light.hlsli"
#include "room_cells.hlsli"
float AmbientLeftAt(float3 hit, bool moving) { return 1; }
#include "fill_light.hlsli"
float DayBrings(DayAt place, float3 d) { return 0; }
float RoomCellCm(uint ring) { return 100; }
float RoomReach(uint ring, float3 world) { return 0; }
uint4 RoomRecord(uint ring, int3 cell) { return 0; }

[numthreads(64, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  const Case c = Cases[id];
  g_level = c.level;
  // Every direction number, and mixed indices.
  const uint index = id < 32 ? 1u << id : id * 0x9E3779B9u;
  uint reference = 0;
  [loop] for (uint bit = 1u, v = 0x80000000u; bit != 0; bit <<= 1, v ^= v >> 1) {
    if ((index & bit) != 0) reference ^= v;
  }
  RoomAt room = NoRoom();
  room.lacks = c.lacks;
  Answers[id * 2] = ShownDiffuse(c.bake, c.ours, room, c.open, c.material, uint2(id & 63u, id >> 6), 7);
  Answers[id * 2 + 1] = float4(BroadLobe(c.roughness), FillOpen(c.distance), SobolSecond(index) == reference,
                               RoomLacks(c.open, c.level));
}
