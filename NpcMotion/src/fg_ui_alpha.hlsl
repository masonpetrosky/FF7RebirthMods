// Extracts full 8-bit UI opacity from FF7 Rebirth's Slate CompositeSDRTexture (B8G8R8A8) into a single-channel
// R8_UNORM texture for NVIDIA Streamline kBufferTypeUIAlpha (69). In HDR mode the game tags UIColorAndAlpha as
// R10G10B10A2_UNORM (2-bit alpha), which causes alpha banding with DLSS Frame Generation Preset B (UI Recomposition).
//
// The game mixes in linear light: shown = UI + (1 - opacity) * scene. DLSS-G takes the UI out of the shown picture and
// lays it over the generated scene in the HDR10 codes themselves, where that same opacity lets a dark scene through a
// bright panel some 15 times too strongly. So with both pictures at hand the opacity written is the one that gives the
// game's mix in codes: 1 - (code of the mix - code of the UI) / code of the scene (NpcMotion/docs/dlss-models.md).
// SPDX-License-Identifier: MIT

cbuffer Params : register(b0) {
  uint g_width;
  uint g_height;
  uint g_invert_alpha;  // 1 if CompositeSDRTexture was cleared to alpha=1 (transmittance), 0 if cleared to alpha=0
  uint g_hdr_mix;       // 1 if g_ui and g_scene are there: HDR10, the game's UI and the scene without it
};

Texture2D<float4> g_ui_sdr : register(t0);
Texture2D<float4> g_ui : register(t1);
Texture2D<float4> g_scene : register(t2);
RWTexture2D<unorm float> g_ui_alpha : register(u0);

static const float kM1 = 2610.0f / 16384.0f, kM2 = 2523.0f / 32.0f;
static const float kC1 = 3424.0f / 4096.0f, kC2 = 2413.0f / 128.0f, kC3 = 2392.0f / 128.0f;

float3 LightOfCode(float3 code) {
  const float3 p = pow(code, 1.0f / kM2);
  return pow(max(p - kC1, 0.0f) / (kC2 - kC3 * p), 1.0f / kM1);
}

float3 CodeOfLight(float3 light) {
  const float3 y = pow(light, kM1);
  return pow((kC1 + kC2 * y) / (1.0f + kC3 * y), kM2);
}

float Max3(float3 v) {
  return max(v.x, max(v.y, v.z));
}

[numthreads(8, 8, 1)]
void ExtractUIAlpha(uint3 tid : SV_DispatchThreadID) {
  if (tid.x >= g_width || tid.y >= g_height) return;
  float a = g_ui_sdr.Load(int3(tid.xy, 0)).a;
  float opacity = g_invert_alpha != 0u ? saturate(1.0f - a) : saturate(a);
  if (g_hdr_mix != 0u) {
    const float3 scene = g_scene.Load(int3(tid.xy, 0)).rgb;
    const float3 ui = g_ui.Load(int3(tid.xy, 0)).rgb;
    const float code = Max3(scene);
    // A black scene says nothing of its share. A glow adds its light at no opacity, and counts as UI as well.
    if (code >= 2.0f / 1023.0f && (opacity > 0.0f || Max3(ui) > 0.0f)) {
      const float3 mix = CodeOfLight(LightOfCode(ui) + (1.0f - opacity) * LightOfCode(scene));
      opacity = saturate(1.0f - Max3(mix - ui) / code);
    }
  }
  g_ui_alpha[tid.xy] = opacity;
}
