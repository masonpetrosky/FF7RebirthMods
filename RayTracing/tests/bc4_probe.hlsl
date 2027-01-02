// Measure the device's BC4 interpolation independently of the survey and its mask packing.
// One 4x4 block per pair of endpoint bytes, selectors 0..7 in the first two rows.
// SPDX-License-Identifier: MIT

Texture2D<float4> Blocks : register(t0);
RWByteAddressBuffer Red : register(u0);

[numthreads(8, 8, 1)]
void Main(uint3 p : SV_DispatchThreadID) {
  uint2 xy = 4 * p.xy + uint2(p.z % 4, p.z / 4);
  Red.Store(4 * ((p.y * 256 + p.x) * 8 + p.z), asuint(Blocks.Load(int3(xy, 0)).r));
}
