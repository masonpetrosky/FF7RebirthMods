// What a surface shows of the bounced light (src/lighting/shown_light.hlsli), for tests/shown_light.hpp's cases; and the numbers
// its rays are drawn by (src/lighting/sobol.hlsli) against the loop they stand for.
// SPDX-License-Identifier: MIT

#include "atmosphere/sky_level.hlsli"
#include "lighting/sobol.hlsli"
#include "gpu/view_layout.h"

struct Case {
  float3 light;
  float day;       // the share of it that is the day's
  float level;     // the player's lift
  float roughness;
  float mirror;    // how far the ray that brings it is a mirror's
  float adjusted;  // the eye
  float lamps;     // how much of what is not the day's it raises too
};
StructuredBuffer<Case> Cases : register(t0);
RWStructuredBuffer<float4> Answers : register(u0);  // ShownDiffuse's; the lobe, the raise, the numbers right, the ray's
                                                    // own raise; a mirror's light and the day's share of it
cbuffer Constants : register(b0) { float pre_exposure; };

static float g_level, g_adjusted;
static float4 ViewRows[FF7RT_VIEW_ROWS];
static float g_day;
static uint bounce_flags;
static const uint kEyeLampsShift = 16;
uint Hash(uint x) { return x; }
uint DayPart() { return 0; }
float BouncedLevel() { return g_level; }
float EyeAdjusted() { return g_adjusted; }
float EyeEnclosed() { return 0.5; }
bool ProbesIrradianceFast(float3 p, float3 n, float3 way, inout uint state, out float3 light) {
  light = 0;
  return false;
}
#include "lighting/day_light.hlsli"
#include "lighting/shown_light.hlsli"

[numthreads(64, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  const Case c = Cases[id];
  g_level = c.level;
  g_adjusted = c.adjusted;
  bounce_flags = uint(c.lamps * 255 + 0.5) << kEyeLampsShift;
  // Every direction number, and mixed indices.
  const uint index = id < 32 ? 1u << id : id * 0x9E3779B9u;
  uint reference = 0;
  [loop] for (uint bit = 1u, v = 0x80000000u; bit != 0; bit <<= 1, v ^= v >> 1) {
    if ((index & bit) != 0) reference ^= v;
  }
  const float raise = EyeRaiseOf(Luminance(c.light) * Raised(c.day, false), c.adjusted);
  g_mirror = c.mirror;
  DayShow(raise);
  float day = c.day;
  const float3 seen = SeenLight(c.light, false, day);
  Answers[id * 3] = ShownDiffuse(c.light);
  Answers[id * 3 + 1] = float4(BroadLobe(c.roughness), raise, SobolSecond(index) == reference, g_day_shown);
  Answers[id * 3 + 2] = float4(seen * DayKeeps(day, g_day_shown), day);
}
