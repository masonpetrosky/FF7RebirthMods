// Stage 5's passes (docs/plan.md, stage 5, "Step 1 in game"), at SampleGI's dispatch right after it: they write the
// game's EnvironmentIrradianceB through the game's own UAV descriptor (u0 here: our root signature's one table points
// at SampleGI's u1), which the patched composite (composite_patch.cpp) takes as the diffuse irradiance where its alpha
// is our marker (above 1.5; SampleGI writes 1 where the probes light the pixel, 0 where they do not).
// SPDX-License-Identifier: MIT

RWTexture2D<float4> EnvironmentIrradianceB : register(u0);

// The first check in game: B as SampleGI wrote it, marked where it is valid, so the composite takes the bake's light as
// SampleGI evaluates it without the composite's AO, multi-bounce factor and steering toward its own probe terms.
[numthreads(8, 8, 1)] void Marker(uint3 id : SV_DispatchThreadID) {
  uint width, height;
  EnvironmentIrradianceB.GetDimensions(width, height);
  if (id.x >= width || id.y >= height) return;
  float4 b = EnvironmentIrradianceB[id.xy];
  if (b.a == 0) return;
  b.a = 2;
  EnvironmentIrradianceB[id.xy] = b;
}
