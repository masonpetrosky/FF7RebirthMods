// Direct deformation shared by the mesh shader comparison and the BLAS refit test.
// SPDX-License-Identifier: MIT

float3 SampleOffset(uint at) {
  uint2 pair = Animation.Load2(at);
  return f16tof32(uint3(pair.x & 65535, pair.x >> 16, pair.y & 65535));
}

float3 Wind(uint id, uint start, uint frames, uint stride, float phase) {
  if (id >= stride || frames == 0 || start > bytes || (start & 3) != 0) return 0;
  if (stride > (bytes - start) / 16 / frames || !(phase >= 0 && phase < 2147483648.0)) return 0;
  float time = phase + 0.5;
  uint b = (uint)time % frames;
  uint a = b == 0 ? frames - 1 : b - 1;
  float3 first = SampleOffset(start + 16 * (stride * a + id));
  float3 second = SampleOffset(start + 16 * (stride * b + id));
  return lerp(first, second, frac(time));
}
