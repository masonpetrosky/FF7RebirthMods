// The light that comes by way of a wall where it is shown, by how far the eye has adjusted (docs/look.md, rule 3).
//
// Every light in the picture comes from something that is there: the sun, a sky as bright as one under such a sun is
// (sky.hpp), lamps, fires, what glows. Nothing of the artists' own bake is in it or decides about it, and where no light
// gets to it is dark.
//   One thing a picture cannot do is what an eye does in a room by day. The room has a hundredth of the light outside, and
// to someone who stands in it it looks lit. So the day's light is shown there as many times stronger as eyes would have
// adjusted: one number for the whole view, measured by rays all round the camera (probes.hlsl, Eye). In the open by day
// it is 1. The light that lamps, fires and what glows throw on walls is raised by it as well (EyeLamps): a cave with a
// lamp at every turn is no less a place that one's eyes get used to. They themselves are not, nor what they light.
//   It is less than 1 where the game holds the picture's exposure for a dark cave and the day through its gate would
// leave that white: an eye closes there, to the day alone. It is applied where light is shown and never on its way, for
// light would raise itself from wall to wall. And what already lies bright, the ground outside a cave's gate or the rock
// by a lamp, is hardly raised (EyeRaise), as an eye does not see that brighter either for standing in the dark.
//
// Include in probes_common.hlsli, after the probes' lookups.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_DAY_LIGHT_HLSLI
#define FF7RT_DAY_LIGHT_HLSLI

// How far a ray brings what it met as the eye sees it there: 0 light on its way to a surface, 1 a mirror's (glossy.hlsli,
// water_reflect.hlsl). A mirror shows a wall as the eye sees it there, and its light takes none of that raise.
static float g_mirror = 0;
// What the day's part of a surface's light is raised by, for the rays that bring what the surface shows (DayShow). 1 for
// all light on its way: the probes' rays and the cells'.
static float g_day_shown = 1;

// How much of the light that began at a lamp, a fire or a glow is raised as the day's is, once it has met a wall.
float EyeLamps() { return ((bounce_flags >> kEyeLampsShift) & 255u) / 255.0; }

// What is left of a light, `day` of it the day's, that part taken `on` times and the rest as EyeLamps says. (A test's
// picture shows one of the two alone.)
float DayKeeps(float day, float on) {
  const float rest = on > 1 ? 1 + (on - 1) * EyeLamps() : 1;  // (an eye that closes, closes to the day)
  return (DayPart() == 1 ? 0 : (1 - day) * rest) + (DayPart() == 2 ? 0 : day * on);
}

#endif
