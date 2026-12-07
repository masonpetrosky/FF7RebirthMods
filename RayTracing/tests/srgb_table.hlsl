// The GPU's own sRGB decode (tests/albedo_test.cpp): Texture is 256 x 1 texels through an sRGB view, texel i holding
// i in its red channel; Out gets each texel's red as the GPU decodes it (float), so the test's CPU side can take
// G-buffer C's colours exactly as the GPU's sampling does.
// SPDX-License-Identifier: MIT

Texture2D<float4> Texture : register(t0);
RWByteAddressBuffer Out : register(u0);

[numthreads(64, 1, 1)] void Main(uint3 id : SV_DispatchThreadID) {
  if (id.x < 256) Out.Store(id.x * 4, asuint(Texture.Load(int3(id.x, 0, 0)).r));
}
