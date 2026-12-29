// The words that the passes of our light share (gi.hlsl, Level; gi.hpp, kLevelBytes): float3 the sky's colour (nits; sky.hpp),
// uint 1 once they are written; from byte 16 on how its light lies (SkySpread there): float2 its lean toward the
// sun, float below the horizon. Behind them lie the level's shadow map and the mist (sun_map.h, mist.h).
// SPDX-License-Identifier: MIT

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
