// A share of the artists' light under ours (docs/recon.md, "One look").
//
// Our light falls where light falls: bright by the window and the fire, dark behind the stove. That is what makes a
// room look lit. But the game's artists lit its rooms with lights that stand nowhere in them, and our rays find none of
// those: under the sills of Kalm's inn there is a hundredth of what the picture was made for, and the eye sees a black
// hole there instead of a wall in the shade.
//
// So a part of what is shown, FillShare(), is the light the game has there (B, its bake), and the rest is ours. In the
// open and in the caves, where the two are about as bright, that changes next to nothing. In the inn it is what lies in
// the shadows. It has no direction worth the name, so our rays shade it: a surface gets as much of it as it is open
// near by (FillOpen), and it is dark under a table and in the folds of a coat.
//
// A plain mean of the two, for the noise of a few rays comes out of it as it went in, and it is there whole in the
// first frame of a new shot. Done where light is shown and never to light on its way: none raises itself from wall to
// wall. What a reflection shows of it: reflections.hlsl, ReflectRrOut.
//
// Here it has the colour of their bake as that is stored, which is not the one the game shows it in. So the game's
// composite adds it to ours, by what B's alpha says of it (fill_mark.h).
// Include in probes_common.hlsli, after bake_light.hlsli and AmbientLeftAt.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_FILL_LIGHT_HLSLI
#define FF7RT_FILL_LIGHT_HLSLI

#include "fill_mark.h"

static const float kFillReach = 100;  // cm: what a ray meets nearer than this shades the fill, the nearer the more

float FillShare() { return asfloat(SkyLevelIn.Load(kFillAt)); }

// Whether B holds the game's own light: SampleGI's alpha is 1 on the surfaces it lights and 0 elsewhere, and all that we
// write there has a mark over it (2 or more).
bool GameBake(float4 bake) { return bake.a > 0.0 && bake.a < 1.5; }

// How much of the fill comes along a ray that went `t` cm to what it met (under 0: it met nothing).
float FillOpen(float t) { return t < 0 ? 1 : saturate(t / kFillReach); }

// What the artists leave of their ambient light on a surface in this shot: they dim it on the things marked for that
// (G-buffer B's alpha byte: `material`), nearly to nothing in a flying cabin that they light by lamps.
float FillDim(float material) { return AmbientDimmed(material) ? asfloat(SkyLevelIn.Load(kFillDimAt)) : 1; }

// B's alpha over light of ours: how bright the artists' part of it is (its luminance, pre-exposed) and how large a part
// of their bake's light that is. `between`, from 0 to 1: which of the two steps of the brightness that it lies between
// (one half: the nearer).
float MarkOf(float light, float part, float between) {
  const float level = floor((log2(max(light, 1e-9)) + kMarkLevelFloor) * kMarkLevelSteps + between);
  if (!(level >= 0 && part > 0)) return f16tof32(kMarkOurs);
  const float of = clamp(round((log2(part) + kMarkPartFloor) * kMarkPartSteps), 0, float(kMarkParts - 1));
  return f16tof32(kMarkOurs + uint(min(level, float(kMarkLevels - 1))) * kMarkParts + uint(of));
}

// That number for each pixel and frame: R2 over the picture, the golden ratio from one frame to the next (as fractions
// of 2^32), so that neighbours and frames share the two steps out by where the light lies between them. Else a wall whose
// light falls off slowly would have contour lines.
float MarkBetween(uint2 pixel, uint frame) {
  return float((pixel.x * 3242174889u + pixel.y * 2447445414u + frame * 2654435769u) >> 8) * (1.0 / 16777216.0);
}

// What a surface shows of the bounced light, for the game's composite: our part of it, and over that the mark which has
// the artists' added. `ours` and B as it was, `bake`, both pre-exposed; `open` the mean of FillOpen over the surface's
// rays; its pixel and the frame.
float4 ShownDiffuse(float4 bake, float3 ours, float open, float material, uint2 pixel, uint frame) {
  const float share = GameBake(bake) ? FillShare() : 0, part = share * open * FillDim(material) * BouncedLevel();
  return float4(min(ours * ((1 - share) * BouncedLevel()), 60000.0),
                MarkOf(Luminance(max(bake.rgb, 0)) * part, part, MarkBetween(pixel, frame)));
}

// How far a surface of this roughness is no mirror, 0 to 1: what it shows is the light round it, not things.
float BroadLobe(float roughness) { return smoothstep(0.10, 0.62, roughness); }

// The bounced light on a surface that a ray met (facing `n`, at the place `there`; `moving`: a character's or a
// prop's), for what shows it: a mirror as the eye sees it there, a rough surface as light on its way (g_mirror), and it
// has the rest of the artists' share where it is shown itself (reflections.hlsl, ReflectRrOut).
//   Their light lifts what lies in the shadows of a room. So a mirror shows no more of it than there is round itself,
// `here` (the ray's start): what is brighter than that, our rays light, or our scene does not know it. (A bucket deep in
// the Mythril Mine mirrored a place by the far gate that had their light alone: a dot like a lamp.) `day`, how much of
// the light is the day's, goes by our part.
float3 SeenLight(float3 light, DayAt here, DayAt there, float3 n, bool moving, inout float day) {
  if (!(g_mirror > 0 && DayBaked(there))) return light;
  const float share = FillShare() * g_mirror;
  const float fill = share * min(DayLevel(there, n), DayMost(here)) * AmbientLeftAt(there.at, moving);
  const float ours = (1 - share) * Luminance(light);
  day *= ours / max(ours + fill, 1e-9);
  return light * (1 - share) + fill;
}
// And the player's lift of it, as far as a mirror shows it: on what the day's hold leaves.
float SeenLift() { return g_mirror > 0 ? exp2(g_mirror * log2(max(BouncedLevel(), 1e-3))) : 1; }

#endif
