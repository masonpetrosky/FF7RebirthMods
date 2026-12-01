// Stand-in for an unshadowed local light draw (tests/local_shadow_test.cpp, Tier 2 RecordLocalUnshadowed check):
// emits `color` (root constants b0) on even X pixels and zero on odd X pixels, exercising non-zero additive RGBA
// compositing (including alpha SSS), zero-pixel early discard, and full game graphics state preservation.
// SPDX-License-Identifier: MIT

cbuffer LightColor : register(b0) {
  float4 color;
};

float4 FakeLocalPS(float4 position : SV_Position) : SV_Target {
  return (uint(position.x) & 1u) == 0u ? color : float4(0, 0, 0, 0);
}
