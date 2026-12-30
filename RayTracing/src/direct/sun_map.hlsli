// The shade of what our scene has not seen yet: the game's shadow map of the whole level (sun_map.h), asked by whatever
// asks whether the sun is seen from a place. The game itself lights by it past its cascades, from where they fade out
// (their own constants: 40 to 80 m in play, 10 to 35 m in cutscenes); nearer than that the cascades take over, whose
// casters our scene learns from the same draws, and nothing is asked here.
// It says shade only where the map does all round (sun_map.hlsl) and some way behind what casts it: its texels are 40 cm
// and more, and near an edge our own rays know better.
// Include after view_layout.h; the includer declares `ByteAddressBuffer SkyLevelIn` and the View's rows, `ViewRows`.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SUN_MAP_HLSLI
#define FF7RT_SUN_MAP_HLSLI

#include "direct/sun_map.h"

// By level (cm): how far out along the surface's normal it is asked, so that a wall does not shade itself; how far
// behind what is in the light's way a place must be, and over how much more its shade becomes whole.
static const float3 kSunMapOut[kSunMapLevels] = {float3(50, 50, 50), float3(100, 100, 150), float3(300, 400, 400)};

// How much of the sun the level keeps from a place (translated world, cm) whose surface faces `n`, 0 to 1. 0 too where
// the map is another light's than the one that comes from `to_sun`.
float LevelShade(float3 place, float3 n, float3 to_sun) {
  const uint4 last = SkyLevelIn.Load4(kSunMapAt + 48u);
  const float2 fade = asfloat(last.zw);
  const float from_camera = length(place - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  const float counts = saturate((from_camera - fade.x) * fade.y);
  if (!(counts > 0)) return 0;
  const float4 along = asfloat(SkyLevelIn.Load4(kSunMapAt + 32u));
  if (!(dot(along.xyz, to_sun) < -0.9999)) return 0;
  const float4 to_x = asfloat(SkyLevelIn.Load4(kSunMapAt)), to_y = asfloat(SkyLevelIn.Load4(kSunMapAt + 16u));
  const float3 world = place - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  [loop] for (uint level = 0; level < kSunMapLevels; ++level) {
    const int shift = int(kSunMapCoarserLog2 * level);
    const float4 p = float4(world + n * kSunMapOut[level].x, 1);
    const float2 at = float2(dot(to_x, p), dot(to_y, p)) / float(1u << shift) - 0.5;
    const int2 texel = int2(floor(at));
    const int2 first = ((asint(last.xy) >> shift) - int(kSunMapBlocks / 2u)) * int(kSunMapBlock);
    if (any(texel < first) || any(texel + 1 >= first + int(kSunMapWide))) continue;
    const float behind = dot(along, p) - kSunMapOut[level].y;
    const float4 comes = asfloat(uint4(SkyLevelIn.Load(SunMapTexelAt(level, texel)),
                                       SkyLevelIn.Load(SunMapTexelAt(level, texel + int2(1, 0))),
                                       SkyLevelIn.Load(SunMapTexelAt(level, texel + int2(0, 1))),
                                       SkyLevelIn.Load(SunMapTexelAt(level, texel + int2(1, 1)))));
    const float4 shade = saturate((behind - comes) / kSunMapOut[level].z);
    const float2 f = at - float2(texel);
    return counts * lerp(lerp(shade.x, shade.y, f.x), lerp(shade.z, shade.w, f.x), f.y);
  }
  return 0;
}

#endif
