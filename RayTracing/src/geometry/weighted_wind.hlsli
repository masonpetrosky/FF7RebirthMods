// Interpolation of the four local type 0 wind transforms, shared by capture replay and gameplay.
// SPDX-License-Identifier: MIT
float4 InterpolateWind(float4 a, float4 b, float t) {
  float d = dot(a, b), angle = acos(saturate(abs(d)));
  float4 q = a * sin((1 - t) * angle) + b * ((d < 0 ? -1 : 1) * sin(t * angle));
  if (dot(q, q) < 1e-6) q = lerp(a, b, t);
  if (dot(q, q) < 1e-6) q = t < 0.5 ? a : b;
  return normalize(q);
}
