// SPDX-License-Identifier: MIT

// Project a ray hit, never the water surface. Send the base texel and fraction,
// a six-bit weight that fades to zero at the view edge, and reversed Z to
// the game's water shader. It already has the matching scene colour and
// depth. Scale Z before packing in half precision for distant surfaces.
uint2 WaterProjection(float4 clip, uint2 offset, uint2 size, float strength, bool filter, out float scaled_z) {
  scaled_z = 1;  // a hit, even if it cannot borrow any detail
  if (!(strength > 0 && clip.w > 0 && clip.z > 0 && clip.z <= clip.w)) return 0;
  const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
  if (!all(uv > 0) || !all(uv < 1)) return 0;
  const float2 edge = min(uv, 1 - uv);
  // A bilinear footprint must stay inside this view, even with a nonzero origin.
  if (any(size < 2)) return 0;
  const float2 local = clamp(uv * size - 0.5, 0.0, float2(size - 1));
  const float2 center = filter ? local : floor(local + 0.5);
  const uint2 base = min(uint2(center), size - 2);
  const uint2 pixel = offset + base;
  const float2 fraction = center - base;
  if (any(pixel >= offset + size) || any(pixel > 8191)) return 0;
  const uint weight = uint(round(strength * smoothstep(0.0, 0.045, min(edge.x, edge.y))));
  if (!weight) return 0;
  scaled_z = max(1.0 / 16384, (clip.z / clip.w) * 1024);
  return uint2(pixel.x | (pixel.y << 13) | (weight << 26), f32tof16(fraction.x) | (f32tof16(fraction.y) << 16));
}

// Camera-ray thickness in cm. A negative gap is foreground or missing depth.
float ShoreWeight(float gap, float distanceCm) {
  return gap >= 0 && distanceCm > 0 ? 1 - smoothstep(0, 16, gap * distanceCm) : 0;
}
