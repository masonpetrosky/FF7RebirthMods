// The artists' light in rooms whose own light our scene does not have (docs/look.md, rule 1).
//
// What is shown is our light, whole: bright by the window and the fire, dark behind the stove. That is what makes a room
// look lit. But some of the game's rooms are lit by nothing that stands in them: the light is in the artists' bake
// alone, no lamp gives it and no window, and our rays leave the room black.
//
// So every room is measured. A probe knows the light that comes to it from all round, by lamps, by what glows, off the
// walls and by day (probes.hlsl, ProbeLacks), and how much the artists have there. Where ours is less than a part of
// theirs, FillLeast(), the room lacks the rest of that part, and so much of their light lies under ours. A room with its
// lamps on has none of it, and its corners are as dark as its lamps leave them. It goes by the room, not by the surface:
// a dark corner of a lit room is a shadow, and stays one.
//
// Their light has no direction worth the name, so our rays shade it: a surface gets as much of it as it is open near by
// (FillOpen), and it is dark under a table and in the folds of a coat. It is there whole in the first frame of a new
// shot. It lies where light is shown and never on light on its way: none raises itself from wall to wall, and none
// counts for what a room has. What a reflection shows of it: reflections.hlsl, ReflectRrOut.
//
// Here it has the colour of their bake as that is stored, which is not the one the game shows it in. So the game's
// composite adds it to ours, by what B's alpha says of it (fill_mark.h).
// Include in probes_common.hlsli, after room_cells.hlsli and AmbientLeftAt.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_FILL_LIGHT_HLSLI
#define FF7RT_FILL_LIGHT_HLSLI

#include "fill_mark.h"

static const float kFillReach = 100;  // cm: what a ray meets nearer than this shades the fill, the nearer the more

// The least light a room has, as a share of the artists'; 0: none of theirs lies under ours anywhere.
float FillLeast() { return asfloat(SkyLevelIn.Load(kFillAt)); }
// What a place lacks of that, 0 to 1, where `own` light comes to it from all round and the artists have `bake`.
float RoomLacks(float own, float bake) {
  const float least = FillLeast() * bake;
  return least > 0 ? saturate(1 - own / least) : 0;
}
// How much of the artists' light lies under ours on a surface, by what the room round it lacks (RoomRound).
float FillShare(RoomAt room) { return FillLeast() * room.lacks; }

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

// What a surface shows of the bounced light, for the game's composite: ours, and over that the mark which has the
// artists' added. `ours` and B as it was, `bake`, both pre-exposed; the `room` round it, the mean of FillOpen over its
// rays, `open`, and its `material` (G-buffer B's alpha); its pixel and the frame.
//   Where they dim their light the room has no say: that is a set which moves, and the probes there have the daylight
// outside. Each surface goes by its own light instead: it has no less than FillLeast() of what they leave of theirs, so
// a face in the cabin is not black where our rays find next to nothing. The composite sees to that, for it knows how
// bright the game shows their light (composite_patch.cpp, PatchFill).
float4 ShownDiffuse(float4 bake, float3 ours, RoomAt room, float open, float material, uint2 pixel, uint frame) {
  const float left = FillDim(material), share = left < 1 ? FillLeast() * left : FillShare(room);
  const float part = GameBake(bake) ? share * open * BouncedLevel() : 0;
  return float4(min(ours * BouncedLevel(), 60000.0),
                MarkOf(Luminance(max(bake.rgb, 0)) * part, part, MarkBetween(pixel, frame)));
}

// How far a surface of this roughness is no mirror, 0 to 1: what it shows is the light round it, not things.
float BroadLobe(float roughness) { return smoothstep(0.10, 0.62, roughness); }

// The bounced light on a surface that a ray met (facing `n`, at the place `there`; `moving`: a character's or a
// prop's), for what shows it: a mirror as the eye sees it there, with the day raised as on any surface that is shown
// (room_cells.hlsli), a rough surface as light on its way (g_mirror), and it has the rest of that raise and of the
// artists' share where it is shown itself (DayShow; reflections.hlsl, ReflectRrOut).
//   Of their light a mirror shows no more than there is round itself, `here` (the ray's start): what is brighter than
// that, our rays light, or our scene does not know it. (A bucket deep in the Mythril Mine mirrored a place by the far
// gate that had their light alone: a dot like a lamp.) `day`, how much of the light is the day's, goes by our part.
float3 SeenLight(float3 light, DayAt here, DayAt there, float3 n, bool moving, inout float day) {
  if (!(g_mirror > 0 && DayBaked(there))) return light;
  const RoomAt room = RoomRound(there.at, n);
  const float raise = exp2(g_mirror * log2(room.raise)), all = 1 + day * (raise - 1);
  light *= all;
  day *= raise / all;
  float fill = g_mirror * FillShare(room);
  if (!(fill > 0)) return light;
  fill *= min(DayLevel(there, n), DayMost(here)) * AmbientLeftAt(there.at, moving);
  const float ours = Luminance(light);
  day *= ours / max(ours + fill, 1e-9);
  return light + fill;
}
// And the player's lift of it, as far as a mirror shows it: on what the day's hold leaves.
float SeenLift() { return g_mirror > 0 ? exp2(g_mirror * log2(max(BouncedLevel(), 1e-3))) : 1; }

#endif
