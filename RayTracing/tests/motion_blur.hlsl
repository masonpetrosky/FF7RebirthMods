// The rectangle that the game's motion blur is drawn over, for its own pixel shaders in motion_blur_test.
// SPDX-License-Identifier: MIT

void Main(uint id : SV_VertexID, out float4 texcoord : TEXCOORD0, out noperspective float4 position : SV_Position) {
  const float2 uv = float2(id == 1 ? 2.0 : 0.0, id == 2 ? 2.0 : 0.0);
  texcoord = float4(uv, 0, 0);
  position = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0, 1);
}
