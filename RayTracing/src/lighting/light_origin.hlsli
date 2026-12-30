// Keep a local light and its receiver in camera-relative coordinates. In
// Kalm the two world coordinates exceed 100,000 cm while a small lamp can
// be 5 cm away. Reassociation loses the low bits of the surface point.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_LIGHT_ORIGIN_HLSLI
#define FF7RT_LIGHT_ORIGIN_HLSLI
float3 TranslateLight(float3 position, float3 pre) {
  // Bound the translation just as for props. This operation also separates
  // the additions. A precise qualifier here disables FMA across the inlined
  // material and shadow calculations on the shipping shader compiler.
  return clamp(position + pre, -1e8, 1e8);
}

// Point and spot lights frequently graze a receiver on the same object.
// In Kalm a 2 cm lift can clear an adjacent piece of clothing. The offset still needs
// to increase with distance (a wall on the ship is 54 m from the view).
// With the default controls, use 1 mm plus 0.5 mm per metre along the
// normal, and 1 mm toward the light. Hair keeps its separate transmission bias.
// The sun's rays start here too from skin and eyes, which our scene has as the game draws them:
// from 2 cm out, a nose, a lid or a lock of hair casts nothing on the face it touches.
// So do a character's rays for the light round it (surface_rays.hlsli, FromCloseBy).
float CloseLift(float normal_bias, float normal_scale, float distance) {
  return 0.05 * normal_bias + 0.25 * normal_scale * distance;
}
float3 LampShadowOrigin(float3 surface, float3 normal, float side, float3 l, float distance,
                        float normal_bias, float normal_scale, float light_bias) {
  const float lift = CloseLift(normal_bias, normal_scale, distance);
  return surface + normal * (side * lift) + l * (0.1 * light_bias);
}

// The shading models that take light from behind their surface too: subsurface (2), two-sided leaves (6) and eyes (9);
// hair has a rule of its own (hair_light.hlsli's BehindHead). Skin (3, 5) is none of them: its direct light ends where
// it turns from the lamp (direct_light.hlsli, GameSkinTerms), and it is blurred only afterwards. (Until 2026-12-25 skin
// asked for its rays there too, four a pixel for every lamp.)
bool LitFromBehind(uint model) { return model == 2u || model == 6u || model == 9u; }

// How far short of a point of a lamp its shadow ray ends (cm): a fifth more than its source sphere's radius, where the
// lamp itself may be modelled, and `clearance` at the least for a lamp the game leaves unshadowed, which may burn
// inside a fitting of the environment's geometry. One the game shadows (`extra` < 0: lamps::Lamp's) lights nothing
// through what stands closer to it: a man's hood 12 to 25 cm from a lamp of 10 cm let its light through onto the
// lining in path tracing (Chapter 14's helicopter, 2026-12-25).
float LampStop(float source_radius, float extra, float clearance) {
  return max(extra < 0 ? 0.0 : max(0.0, clearance), source_radius * 1.2);
}

#endif
