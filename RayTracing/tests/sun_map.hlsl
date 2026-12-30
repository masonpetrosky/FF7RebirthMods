// How much of the sun our copy of the level's shadow map keeps from places given one by one (src/direct/sun_map.hlsli), for
// tests/sun_map_test.cpp.
// SPDX-License-Identifier: MIT

#include "../src/gpu/view_layout.h"

struct Point {
  float3 place;  // translated world, cm
  float3 normal;
};
StructuredBuffer<Point> Points : register(t0);
ByteAddressBuffer SkyLevelIn : register(t1);
RWStructuredBuffer<float> Shade : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0) {
  float3 to_sun;
  uint count;
};

#include "../src/direct/sun_map.hlsli"

[numthreads(64, 1, 1)] void Look(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * 1024 + group.x) * 64 + lane;
  if (i < count) Shade[i] = LevelShade(Points[i].place, Points[i].normal, to_sun);
}
