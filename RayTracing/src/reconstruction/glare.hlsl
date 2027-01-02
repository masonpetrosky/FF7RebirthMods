// GlareExpansionPS (docs/lighting-tests.md). Integrate each source footprint in reconstructed linear light,
// then expand to the game's half-display grid using the overlap of source and destination texels.
// SPDX-License-Identifier: MIT

Texture2D<float3> Picture : register(t0);
RWTexture2D<float3> Expanded : register(u0);
SamplerState LinearClamp : register(s0);
cbuffer Settings : register(b0) {
  uint2 Grid;
  uint Block;
  float Scale;
};

float3 Mean3x3(uint2 origin) {
  float3 sum = 0;
  [unroll] for (uint y = 0; y < 3; ++y)
    [unroll] for (uint x = 0; x < 3; ++x)
      sum += Picture.Load(int3(origin + uint2(x, y), 0));
  return sum / 9.0;
}

void Store(uint2 p, float3 light) {
  Expanded[p] = min(light, 64512.0) * Scale;
}

[numthreads(8, 8, 1)]
void Main(uint2 p : SV_DispatchThreadID) {
  if (any(p >= Grid)) return;
  if (Block == 3) {
    // 3:2 expansion. Each pair of adjacent source texels A,B contributes A, (A+B)/2, B on that axis.
    uint2 origin = p * 6;
    float3 tl = Mean3x3(origin);
    float3 tr = Mean3x3(origin + uint2(3, 0));
    float3 bl = Mean3x3(origin + uint2(0, 3));
    float3 br = Mean3x3(origin + uint2(3, 3));
    uint2 q = 3 * p;
    Store(q, tl);
    Store(q + uint2(1, 0), (tl + tr) * 0.5);
    Store(q + uint2(2, 0), tr);
    Store(q + uint2(0, 1), (tl + bl) * 0.5);
    Store(q + uint2(1, 1), (tl + tr + bl + br) * 0.25);
    Store(q + uint2(2, 1), (tr + br) * 0.5);
    Store(q + uint2(0, 2), bl);
    Store(q + uint2(1, 2), (bl + br) * 0.5);
    Store(q + uint2(2, 2), br);
    return;
  }

  // 2:1 expansion. Four bilinear taps average a 4 by 4 area, repeated into all four output texels.
  float2 inv = 1.0 / Grid;
  float3 a = Picture.SampleLevel(LinearClamp, (p + float2(0.25, 0.25)) * inv, 0);
  float3 b = Picture.SampleLevel(LinearClamp, (p + float2(0.75, 0.25)) * inv, 0);
  float3 c = Picture.SampleLevel(LinearClamp, (p + float2(0.25, 0.75)) * inv, 0);
  float3 d = Picture.SampleLevel(LinearClamp, (p + float2(0.75, 0.75)) * inv, 0);
  float3 value = min((a + b + c + d) * 0.25, 64512.0) * Scale;
  Expanded[2 * p] = value;
  Expanded[2 * p + uint2(1, 0)] = value;
  Expanded[2 * p + uint2(0, 1)] = value;
  Expanded[2 * p + uint2(1, 1)] = value;
}
