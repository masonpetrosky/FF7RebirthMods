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
float3 LampShadowOrigin(float3 surface, float3 normal, float side, float3 l, float distance,
                        float normal_bias, float normal_scale, float light_bias) {
  const float lift = 0.05 * normal_bias + 0.25 * normal_scale * distance;
  return surface + normal * (side * lift) + l * (0.1 * light_bias);
}
#endif
