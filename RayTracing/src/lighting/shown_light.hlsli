// What a surface shows of the bounced light: ours, whole, and nothing of the artists' (docs/look.md, rule 1), the day's
// part of it as an eye that has adjusted to the place sees it (day_light.hlsli).
//
// Include in probes_common.hlsli, after the probes' lookups.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SHOWN_LIGHT_HLSLI
#define FF7RT_SHOWN_LIGHT_HLSLI

// SampleGI's alpha is 1 on the surfaces the game lights and 0 elsewhere. Over ours it is kOurs, by which the game's
// composite knows it (composite_patch.hpp).
static const float kOurs = 2;

// Our light on a surface, `ours` (pre-exposed), as B takes it, with the player's own lift of it.
float4 ShownDiffuse(float3 ours) { return float4(min(ours * BouncedLevel(), 60000.0), kOurs); }

// How far a surface of this roughness is no mirror, 0 to 1: what it shows is the light round it, not things.
float BroadLobe(float roughness) { return smoothstep(0.10, 0.62, roughness); }

// What the day is raised by on a surface that has `day` nits of it (E / pi): as much as the eye has adjusted where that is
// little, and less the nearer the raised light would come to kEyeFull of the picture's white.
static const float kEyeFull = 0.25;
float EyeRaiseOf(float day, float adjusted) {
  const float more = adjusted - 1;
  return more > 0 ? 1 + more / (1 + more * day * pre_exposure / kEyeFull) : adjusted;  // (closed: all alike)
}
// How much of a surface's light is raised, `day` of it the day's.
float Raised(float day, bool moving) { return day * (moving ? EyeEnclosed() : 1) + (1 - day) * EyeLamps(); }
// And on one at `p` (translated world) that faces `normal`, by the light the probes have there. Inside something that
// moves, a cabin, they stand in the day outside: `moving` takes as much of it as the eye found in there (EyeEnclosed).
float EyeRaise(float3 p, float3 normal, bool moving, uint seed) {
  if (!(EyeAdjusted() > 1)) return EyeAdjusted();
  float3 light;
  uint state = Hash(seed);
  if (!ProbesIrradianceFast(p - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, normal, normal, state, light)) return 1;
  return EyeRaiseOf(Luminance(light) * Raised(g_day, moving), EyeAdjusted());
}

// The rays traced from here on bring the light that a surface shows, as far as it is no mirror; `raise` of its day.
void DayShow(float raise) { g_day_shown = g_mirror < 1 ? exp2((1 - g_mirror) * log2(raise)) : 1; }

// The bounced light on a surface that a ray met (`moving`: a character's or a prop's), for what shows it: a mirror as the
// eye sees it there, with the day as strong as on any surface that is shown, a rough surface as light on its way
// (g_mirror), and it has the rest of that raise where it is shown itself (DayShow). `day`: how much of the light is the
// day's.
float3 SeenLight(float3 light, bool moving, inout float day) {
  if (!(g_mirror > 0) || EyeAdjusted() == 1) return light;
  const float raise = EyeRaiseOf(Luminance(light) * Raised(day, moving), EyeAdjusted());
  const float shown = exp2(g_mirror * log2(raise)), rest = shown > 1 ? 1 + (shown - 1) * EyeLamps() : 1;
  const float all = day * shown + (1 - day) * rest;
  day *= shown / all;
  return light * all;
}
// And the player's lift of it, as far as a mirror shows it.
float SeenLift() { return g_mirror > 0 ? exp2(g_mirror * log2(max(BouncedLevel(), 1e-3))) : 1; }

#endif
