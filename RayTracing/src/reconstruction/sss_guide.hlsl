// DLSS Ray Reconstruction's screen-space subsurface scattering guide (src/reconstruction/sss_guide.hpp; NVIDIA's DLSS-RR Integration
// Guide, 3.4.12): per pixel, luminance(colour after the game's subsurface pass - colour before it), 0 where the pixel
// has no subsurface material, luminance(s) = (s.r + 2 s.g + s.b) / 4.
//
// The game's pass (8760: the setup 36221 and two blurs 36238, 36246 at half resolution, compute; the recombine draw
// 36259) reads the scene colour as the lights left it, where subsurface pixels (shading models 3, 5 and 9 in G-buffer
// B's alpha) hold their diffuse light without the base colour and its luminance in alpha, and writes a new scene
// colour: (D + w tint (blurred - D)) base + S, with D = f rgb the diffuse light and S = (1 - f) rgb the specular,
// f = alpha / luminance(rgb); every other pixel is copied. So the colour before the pass is D base + S: what the
// recombine gives with no blur (w = 0). Checked on 8760's draw: the whole formula is within 0.2% of the draw's output
// on nine pixels in ten (the rest: the blur's fade by depth, which this pass does not need).
//
// Run right after the recombine draw (the add-on's AtSubsurfaceDraw) on the draw's own descriptors: Before
// (SubsurfaceInput0), G-buffers B and C (C through the game's sRGB view: linear here). The draw's output has no
// descriptor yet: its texels are copied to the head of Rows, and the guide's rows are written behind them (two
// R16_FLOAT texels a thread, one word), from where the pass's caller copies them into the guide's texture.
// SPDX-License-Identifier: MIT

#include "lighting/game_surface.hlsli"

Texture2D<float4> Before : register(t0);
Texture2D<float4> GBufferB : register(t1);
Texture2D<float4> GBufferC : register(t2);
RWByteAddressBuffer Rows : register(u0);

cbuffer Constants : register(b0) {
  uint width;        // the textures' pixels
  uint height;
  uint after_pitch;  // bytes a row of the output's texels (R16G16B16A16_FLOAT), which start Rows
  uint guide_at;     // where the guide's rows start in Rows
  uint guide_pitch;  // bytes a row of them (R16_FLOAT)
};

float GuideAt(uint2 p) {
  const float4 b = GBufferB.Load(int3(p, 0));
  const uint model = uint(round(b.a * 255.0)) & 15u;
  if (model != kGamePreintegratedSkin && model != kGameSubsurfaceProfile && model != kGameEye) return 0;
  const float3 c = GBufferC.Load(int3(p, 0)).rgb;
  const float3 base = model == kGameEye ? c : c * (1.0 - b.r);
  const float4 lit = Before.Load(int3(p, 0));
  const float diffuse = saturate(max(1e-5, lit.a) / max(1e-5, dot(lit.rgb, float3(0.2126, 0.7152, 0.0722))));
  const float3 before = lit.rgb * (diffuse * base + (1.0 - diffuse));
  const uint2 texel = Rows.Load2(p.y * after_pitch + p.x * 8);
  const float3 after = float3(f16tof32(texel.x), f16tof32(texel.x >> 16), f16tof32(texel.y));
  const float3 s = after - before;
  const float guide = (s.r + 2.0 * s.g + s.b) * 0.25;
  return isfinite(guide) ? clamp(guide, -60000.0, 60000.0) : 0;
}

[numthreads(8, 8, 1)]
void Main(uint3 id : SV_DispatchThreadID) {
  const uint2 p = uint2(id.x * 2, id.y);
  if (p.x >= width || p.y >= height) return;
  const uint first = f32tof16(GuideAt(p));
  const uint second = p.x + 1 < width ? f32tof16(GuideAt(p + uint2(1, 0))) : 0;
  Rows.Store(guide_at + p.y * guide_pitch + id.x * 4, first | (second << 16));
}
