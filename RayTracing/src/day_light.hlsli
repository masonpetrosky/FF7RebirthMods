// The day's light where it is shown, by how far the eye has adjusted (docs/look.md, rule 2).
//
// Every light in the picture comes from something that is there: the sun, a sky as bright as one under such a sun is
// (sky.hpp), lamps, fires, what glows. Nothing of the artists' own bake is in it or decides about it, and where no light
// gets to it is dark.
//   One thing a picture cannot do is what an eye does in a room by day. The room has a hundredth of the light outside, and
// to someone who stands in it it looks lit. So the day's light is shown there as many times stronger as eyes would have
// adjusted: one number for the whole view, measured by rays all round the camera (probes.hlsl, Eye). In the open, by
// night and where lamps light a place it is 1. It is less than 1 where the game holds the picture's exposure for a dark
// cave and the day through its gate would leave that white: an eye closes there. It is applied where light is shown and never on its way, for light would
// raise itself from wall to wall. And what already lies bright in the day, the ground outside a cave's gate, is hardly
// raised (EyeRaise), as an eye does not see that brighter either for standing in the dark.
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

// What is left of a light, `day` of it the day's, that part taken `on` times. (A test's picture shows one of the two
// alone.)
float DayKeeps(float day, float on) { return (DayPart() == 1 ? 0 : 1 - day) + (DayPart() == 2 ? 0 : day * on); }

#endif
