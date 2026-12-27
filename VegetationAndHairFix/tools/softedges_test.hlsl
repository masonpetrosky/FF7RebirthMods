// A strand over a rectangle, into the layers it is opaque enough for (softedges_test.cpp's StrandDraw).
// SPDX-License-Identifier: MIT

cbuffer Constants : register(b0) {
  float4 g_rect;  // left, top, right, bottom in clip space
  float4 g_albedo;
  float4 g_normal;
  float g_depth;
  uint g_samples;
};

float4 StrandVertex(uint id : SV_VertexID) : SV_Position {
  return float4(id & 1 ? g_rect.z : g_rect.x, id & 2 ? g_rect.w : g_rect.y, g_depth, 1.0);
}

void StrandPixel(out float4 albedo : SV_Target0, out float4 normal : SV_Target1, out uint samples : SV_Coverage) {
  albedo = g_albedo;
  normal = g_normal;
  samples = g_samples;
}
