// Extracts full 8-bit UI opacity from FF7 Rebirth's Slate CompositeSDRTexture (B8G8R8A8) into a single-channel
// R8_UNORM texture for NVIDIA Streamline kBufferTypeUIAlpha (69). In HDR mode the game tags UIColorAndAlpha as
// R10G10B10A2_UNORM (2-bit alpha), which causes alpha banding with DLSS Frame Generation Preset B (UI Recomposition).
// SPDX-License-Identifier: MIT

cbuffer Params : register(b0) {
  uint g_width;
  uint g_height;
  uint g_invert_alpha;  // 1 if CompositeSDRTexture was cleared to alpha=1 (transmittance), 0 if cleared to alpha=0
  uint g_pad;
};

Texture2D<float4> g_ui_sdr : register(t0);
RWTexture2D<unorm float> g_ui_alpha : register(u0);

[numthreads(8, 8, 1)]
void ExtractUIAlpha(uint3 tid : SV_DispatchThreadID) {
  if (tid.x >= g_width || tid.y >= g_height) return;
  float a = g_ui_sdr.Load(int3(tid.xy, 0)).a;
  g_ui_alpha[tid.xy] = g_invert_alpha != 0u ? saturate(1.0f - a) : saturate(a);
}
