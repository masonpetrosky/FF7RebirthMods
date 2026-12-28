// What src/bake_light.hlsli lets through of the daylight and raises it by where it is shown, for tests/bake_light.hpp's
// places in a grid made there, and what src/fill_light.hlsli shows of a surface's light there: of each query the mean
// over kDraws draws of its random cells.
// SPDX-License-Identifier: MIT

#include "game_surface.hlsli"
#include "sky_level.hlsli"
#include "view_layout.h"

struct Query {
  float3 at;      // the place a ray starts from (translated world, cm)
  float nits;     // of the light it brings
  float3 along;   // the ray's way
  float mirror;   // how far it is a mirror's ray, 0 to 1
  float3 there;   // where the light comes from
  float brings;   // the daylight our scene brings from the ray's side (DayBrings)
  float3 normal;  // the surface's there
  float day;      // how much of that light is the day's
  float moving;   // whether the surface there is a character's
  float rest;     // what the room at the place has of light that is not the day's, as a share of the bake's
  float upright;  // the daylight our scene brings from above and below (under 0: as much as `brings`)
};
ByteAddressBuffer SkyLevelIn : register(t0);
StructuredBuffer<Query> Queries : register(t1);
RWStructuredBuffer<float4> Answers : register(u0);  // the shares of the sky, of the sun, of the light from there; nits;
                                                    // then: the region's sun at the place; the light there as
                                                    // shown, how much of it is the day's, and what comes of it;
                                                    // then: what the day is raised by on a surface at the place
                                                    // that faces along the ray
cbuffer Constants : register(b0) {
  float3 to_sun;
  float bounced_level;
  float3 pre_view_translation;
};

static const uint kDraws = 4096;
static float4 ViewRows[FF7RT_VIEW_ROWS];
static float g_brings, g_rest, g_upright;
uint DayPart() { return 0; }
float BouncedLevel() { return bounced_level; }
float Random(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return float(((word >> 22u) ^ word) >> 8) * (1.0 / 16777216.0);
}

#include "bake_light.hlsli"
#include "room_cells.hlsli"
// (As in the artists' dimmed shots; whose surface has their mark is tests/sun_on_cast.hpp's.)
float AmbientLeftAt(float3 hit, bool moving) { return moving ? asfloat(SkyLevelIn.Load(kFillDimAt)) : 1; }
#include "fill_light.hlsli"
float DayBrings(DayAt place, float3 d) { return g_brings; }
float RoomCellCm(uint ring) { return GridCellCm(min(ring, 1)); }
float RoomReach(uint ring, float3 world) { return ring == 0; }
uint4 RoomRecord(uint ring, int3 cell) {  // (rooms that have no light of their own)
  RoomCell room = (RoomCell)0;
  room.lacks = 1;
  room.comes_along = room.comes_against = float3(g_brings, g_brings, g_upright);
  uint2 word;
  if (DayWord(ring, cell, word)) RoomRaise(word, g_rest, 1, room);
  return RoomPack(room, cell);
}

[numthreads(1, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  const Query q = Queries[id];
  ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION] = float4(pre_view_translation, 0);
  g_mirror = q.mirror;
  g_brings = q.brings;
  g_rest = q.rest;
  g_upright = q.upright < 0 ? q.brings : q.upright;
  uint state = id * 0x9E3779B9u + 1;
  float4 sum = 0, more = 0;
  for (uint i = 0; i < kDraws; ++i) {
    const DayAt here = DayPlace(q.at, 0.5 * q.along, state), there = DayPlace(q.there, 0.5 * q.normal, state);
    sum.x += DaySky(here, 1, q.along, q.nits);
    sum.y += DaySun(here, -q.along, q.nits);  // (on a surface there that faces back along the ray)
    sum.z += DayThrough(here, 1, q.along, q.nits, q.day);
    sum.w += DayBaked(here) ? DayLevel(here, q.along) : 0;
    more.x += SunWithin(here);
    float day = q.day;
    const float seen = SeenLight(q.nits, here, there, q.normal, q.moving != 0, day).x;
    more.y += seen * SeenLift();
    more.z += day;
    more.w += seen * DayThrough(here, 1, q.along, seen, day);
  }
  DayShow(RoomRound(q.at, q.along));
  Answers[id * 3] = sum / kDraws;
  Answers[id * 3 + 1] = more / kDraws;
  Answers[id * 3 + 2] = g_day_shown;
}
