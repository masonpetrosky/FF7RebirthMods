// What the game's mist does to the light a ray of ours brings (mist.h; docs/recon.md, "The game's mist"). A mirror shows
// what the eye would see there, and between that and the mirror the game has mist: before the Mythril Mine's gate it is
// most of what there is to see, a white sheet twice as bright as the wood behind it.
//
// Include after view_layout.h and surface_rays.hlsli (Random); the includer declares `ByteAddressBuffer SkyLevelIn` and
// the View's rows, `ViewRows`.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_MIST_HLSLI
#define FF7RT_MIST_HLSLI

#include "atmosphere/mist.h"

// The game's mist ends there (cm), and a ray looks into it so many times at the most, once for so much of its way.
static const float kMistEnds = 20000, kMistLook = 1000;
static const uint kMistLooks = 8;

float3 MistLightOf(uint v) {
  return float3(v & 511u, (v >> 9) & 511u, (v >> 18) & 511u) * exp2(float(v >> 27) - 24);
}

// The mist at `p` (translated world), in a cell near it at random, the nearer the likelier, so that no cell shows: the
// light a metre of it sends on (rgb, nits) and what a metre takes (a). None where the camera has not looked yet.
float4 MistNear(float3 p, float3 near) {
  const float3 world = p - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  [loop] for (uint level = 0; level < kMistLevels; ++level) {
    const int3 cell = int3(floor(world / MistCellCm(level) + near - 0.5));
    const uint2 found = SkyLevelIn.Load2(MistAddress(level, cell));
    if ((found.y >> 16) == MistTag(cell)) return float4(MistLightOf(found.x), f16tof32(found.y & 0xFFFFu));
  }
  return 0;
}

// How far a ray's light comes that met something `t` cm off (none: below 0), or that was asked no further than `reach`.
float MistWay(float t, float reach) { return t >= 0 ? t : reach > 0 ? reach : kMistEnds; }

// The light `radiance` that comes from `t` cm along the ray, as it arrives at its start.
float3 ThroughMist(float3 origin, float3 direction, float t, float3 radiance, inout uint state) {
  if (SkyLevelIn.Load(kMistAt) == 0) return radiance;
  const float way = min(t, kMistEnds);
  const uint looks = uint(clamp(ceil(way / kMistLook), 1.0, float(kMistLooks)));
  float3 light = 0;
  float left = 1;
  // The looks lie closer together near the start: the way's square root in equal parts.
  const float jitter = Random(state);
  float from = 0;
  [loop] for (uint i = 0; i < looks; ++i) {
    const float end = float(i + 1) / float(looks), to = way * end * end;
    const float metres = (to - from) * 0.01;
    const float3 near = float3(Random(state), Random(state), Random(state));
    const float4 mist = MistNear(origin + direction * lerp(from, to, jitter), near);
    const float through = exp(-mist.a * metres);
    // (What a stretch sends on is dimmed by what of the stretch lies before it: the mean of that over it.)
    light += left * mist.rgb * (mist.a * metres > 1e-3 ? (1 - through) / mist.a : metres);
    left *= through;
    from = to;
  }
  return radiance * left + light;
}

#endif
