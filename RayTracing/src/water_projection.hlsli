// SPDX-License-Identifier: MIT

// Project a ray hit, never the water surface. Send the pixel centre's index,
// a six-bit weight that fades to zero at the view edge, and reversed Z to
// the game's water shader. It already has the matching scene colour and
// depth. Scale Z before packing in half precision for distant surfaces.
uint WaterProjection(float4 clip, uint2 offset, uint2 size, float strength, out float scaled_z) {
  scaled_z = 1;  // a hit, even if it cannot borrow any detail
  if (!(strength > 0 && clip.w > 0 && clip.z > 0 && clip.z <= clip.w)) return 0;
  const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
  if (!all(uv > 0) || !all(uv < 1)) return 0;
  const float2 edge = min(uv, 1 - uv);
  const uint2 pixel = offset + uint2(uv * size);
  if (any(pixel >= offset + size) || any(pixel > 8191)) return 0;
  const uint weight = uint(round(strength * smoothstep(0.0, 0.045, min(edge.x, edge.y))));
  if (!weight) return 0;
  scaled_z = max(1.0 / 16384, (clip.z / clip.w) * 1024);
  return pixel.x | (pixel.y << 13) | (weight << 26);
}
