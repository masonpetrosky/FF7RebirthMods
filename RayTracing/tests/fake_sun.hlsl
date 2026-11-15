// The offline test's stand-in for the game's sun draw (tests/sun_shadow_test.cpp, the pass in game form): it reads
// what the game's draw reads (one table with the scene depth, G-buffers A and B and the light attenuation texture, a
// root view, a constant buffer and root constants) and writes all of it into its own render target, under a depth
// test against its own depth buffer, as a 4-vertex strip. Any state src/sun_pass.cpp left changed (render targets,
// depth, root signature, root arguments, pipeline, topology) changes its picture.
// SPDX-License-Identifier: MIT

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2);
Texture2D<float4> Attenuation : register(t3);
ByteAddressBuffer Extra : register(t4);
cbuffer Light : register(b0) {
  float4 light0;
};
cbuffer Small : register(b1) {
  float2 k;
};

// A full-screen quad as a triangle strip at depth 0.25 (drawn as a list it would cover half the screen).
float4 FakeVS(uint id : SV_VertexID) : SV_Position {
  const float2 p = float2(id & 1, id >> 1);
  return float4(p * float2(2, -2) + float2(-1, 1), 0.25, 1);
}

float4 FakePS(float4 position : SV_Position) : SV_Target {
  const int3 at = int3(position.xy, 0);
  const float4 a = Attenuation.Load(at);
  return float4(a.x * light0.x + Depth.Load(at), a.y + GBufferA.Load(at).x * light0.y,
                a.z * k.x + asfloat(Extra.Load(0)), a.w + k.y + GBufferB.Load(at).w);
}
