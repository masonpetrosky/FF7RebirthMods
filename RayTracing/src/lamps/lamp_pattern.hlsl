// Take the light's angular image at its draw. Its SRV and pixel-shader
// resource state are the game's. Never keep the descriptor past the draw.
// SPDX-License-Identifier: MIT
#include "lamps/lamp_pattern.h"

Texture2D<float4> Source : register(t0);
RWByteAddressBuffer Pattern : register(u0);
cbuffer Lamp : register(b0) {
  float3 axis;
  uint stamp;
  float3 tangent;
};

void CapturePattern(float4 position : SV_Position) {
  uint2 uv = uint2(position.xy);
  if (any(uv >= FF7RT_PATTERN_EDGE)) return;
  uint2 size;
  Source.GetDimensions(size.x, size.y);
  // The game binds 64-square BC6H. Sample any smaller streamed mip at the
  // same angular positions. An unbound texture gives the lamp its full light.
  float3 rgb = 1;
  if (all(size > 0)) {
    const uint2 pixel = min(uint2(position.xy * (1.0 / FF7RT_PATTERN_EDGE) * size), size - 1);
    rgb = Source.Load(int3(pixel, 0)).rgb;
    if (!all(isfinite(rgb))) rgb = 1;
  }
  if (all(uv == 0)) {
    Pattern.Store4(0, uint4(asuint(axis), stamp));
    Pattern.Store4(16, uint4(asuint(tangent), 0));
  }
  uint3 half_rgb = f32tof16(clamp(rgb, 0.0, 65504.0));
  Pattern.Store2(32 + 8 * (uv.y * FF7RT_PATTERN_EDGE + uv.x), uint2(half_rgb.x | (half_rgb.y << 16), half_rgb.z));
}
