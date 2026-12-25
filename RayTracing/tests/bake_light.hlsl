// What src/bake_light.hlsli lets through of the daylight, for tests/bake_light.hpp's places in a grid made there, and
// what src/fill_light.hlsli shows of a surface's light there: of each query the mean over kDraws draws of its random
// cells.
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
  float lamps;    // the other light our scene brings from that side
  float moving;   // whether the surface there is a character's
};
ByteAddressBuffer SkyLevelIn : register(t0);
StructuredBuffer<Query> Queries : register(t1);
RWStructuredBuffer<float4> Answers : register(u0);  // the shares of the sky, of the sun, of the light from there; nits;
                                                    // then: the region's sun at the place; the light there as
                                                    // shown, how much of it is the day's, and what comes of it
cbuffer Constants : register(b0) {
  float3 to_sun;
  float bounced_level;
  float3 pre_view_translation;
};

static const uint kDraws = 4096;
static float4 ViewRows[FF7RT_VIEW_ROWS];
static float2 g_brings;
uint DayPart() { return 0; }
float BouncedLevel() { return bounced_level; }
float Random(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return float(((word >> 22u) ^ word) >> 8) * (1.0 / 16777216.0);
}

#include "bake_light.hlsli"
// (As in the artists' dimmed shots; whose surface has their mark is tests/sun_on_cast.hpp's.)
float AmbientLeftAt(float3 hit, bool moving) { return moving ? asfloat(SkyLevelIn.Load(kFillDimAt)) : 1; }
#include "fill_light.hlsli"
float2 DayBrings(DayAt place, float3 d) { return g_brings; }

[numthreads(1, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  const Query q = Queries[id];
  ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION] = float4(pre_view_translation, 0);
  g_mirror = q.mirror;
  g_brings = float2(q.brings, q.lamps);
  uint state = id * 0x9E3779B9u + 1;
  float4 sum = 0, more = 0;
  for (uint i = 0; i < kDraws; ++i) {
    const DayAt here = DayPlace(q.at, 0.5 * q.along, state), there = DayPlace(q.there, 0.5 * q.normal, state);
    sum.x += DaySky(here, 1, q.along, q.nits);
    sum.y += DaySun(here, -q.along, q.nits);  // (on a surface there that faces back along the ray)
    sum.z += DayThrough(here, 1, q.along, there, q.nits, q.day);
    sum.w += DayBaked(here) ? DayLevel(here, q.along) : 0;
    more.x += SunWithin(here);
    float day = q.day;
    const float seen = SeenLight(q.nits, here, there, q.normal, q.moving != 0, day).x;
    more.y += seen * SeenLift();
    more.z += day;
    more.w += seen * DayThrough(here, 1, q.along, there, seen, day);
  }
  Answers[id * 2] = sum / kDraws;
  Answers[id * 2 + 1] = more / kDraws;
}
