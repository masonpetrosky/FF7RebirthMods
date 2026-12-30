// How a lamp's light falls off with the distance, for every shader that lights by the lamps' records (src/lamps/lamps.hpp):
// the game's window over the square law, and the light a lamp is given beside its own (src/lamps/lamp_lift.hpp).
//   That light is none of the game's. A surface has it as it has the light round it, with the bounced light's passes, in
// ray tracing as in path tracing, and what shines has its gleam with the reflections (path_indirect.hlsl); the lamp's own
// is the direct light's, with the highlights that the artists gave it. A ray's hit takes both (lamps.hlsli).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LAMP_LIGHT_HLSLI
#define FF7RT_LAMP_LIGHT_HLSLI

// The game's window: 1 near a lamp, 0 from its reach on. Zero inverse marks an absent light.
float LampWindow(float d2, float inv_radius) {
  const float x = d2 * inv_radius * inv_radius, w = saturate(1 - x * x);
  return inv_radius > 0 ? w * w : 0;
}

// Whether a lamp has a light beside its own: `c` its record's direction and outer cosine, `scale` the word after them.
bool LampLifted(float4 c, float scale) { return !(c.w > -2) && scale > 0; }

// How far its own light reaches (the inverse, 1 / cm). `inv_radius`, the record's, is how far any light of it does.
float LampOwnReach(float4 c, float scale, float inv_radius) { return LampLifted(c, scale) ? c.x : inv_radius; }

// The light beside its own `d2` (cm^2) from it, for each unit of its colour (1 / cm^2). It comes from a source as large
// as a lamp's shade and the wall behind it (c.y, cm^2): near the lamp its own light is the stronger.
float LampAdded(float d2, float4 c, float scale, float inv_radius) {
  return LampLifted(c, scale) ? scale * LampWindow(d2, inv_radius) / (d2 + c.y) : 0;
}

#endif
