// The game's surface as its ambient and reflection composite reads its G-buffer (Kalm 14568's DXIL; NPC Motion's
// rr_guides.hlsl): roughness, F0, the game's fit of GGX's directional albedo and its multiple-scattering compensation.
// Shared by the path tracer (path_trace.hlsli), the reflections, the screen probes and the direct light
// (direct_light.hlsli).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_GAME_SURFACE_HLSLI
#define FF7RT_GAME_SURFACE_HLSLI

// The shading models (G-buffer B's alpha & 15) the game's light shaders give light to.
static const uint kGameDefaultLit = 1, kGamePreintegratedSkin = 3, kGameSubsurfaceProfile = 5, kGameHair = 7,
                  kGameCloth = 8, kGameEye = 9;

// Skin and eyes need more rays before the game blurs the light. Model 2
// is also used for translucent foliage and curtains.
bool GameSkin(uint model) { return model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile; }
bool FineDiffuse(uint model) { return GameSkin(model) || model == kGameEye; }
// What a character is under its clothes: skin, eyes and hair.
bool IsBody(uint model) { return FineDiffuse(model) || model == kGameHair; }
// A character's strands that are of another model: brows, lashes and stubble are drawn as any surface is, fur as cloth
// (body_marks.hlsl finds which pixels are theirs; none is unlit).
bool MayBeStrands(uint model) { return !IsBody(model) && model != 0; }
// The surfaces whose sun the artists dim for a shot (sun_scale.hlsli): a bit of G-buffer B's alpha byte. And those
// whose ambient light they dim (the View's environment light modifier: fill_light.hlsli).
static const uint kSunDimmed = 32, kAmbientDimmed = 16;
uint MaterialByte(float material) { return uint(round(saturate(material) * 255)); }
bool SunDimmed(float material) { return (MaterialByte(material) & kSunDimmed) != 0; }
bool AmbientDimmed(float material) { return (MaterialByte(material) & kAmbientDimmed) != 0; }

// The roughness the composite shades with: G-buffer B's blue; skin's x 0.93655, hair's 0.48.
float GameRoughness(float gbuffer_b_blue, uint model) {
  if (model == kGamePreintegratedSkin) return gbuffer_b_blue * 0.93655;
  if (model == kGameHair) return 0.48;
  return gbuffer_b_blue;
}

// For the eye model this channel describes the sclera.
float GameMetallic(float red, uint model) { return model == kGameEye ? 0.0 : red; }

// F0: the dielectric's from G-buffer A's alpha (clamp(s < 2/3 ? 0.06 s : 0.36 s - 0.2, 0, 0.16)), toward the base
// colour by the metallic (G-buffer B's red; none for eyes). The composite's wet and underwater variants (its View's
// WetnessIntensity and fog medium's IOR) are left out: off in the captures.
float3 GameF0(float gbuffer_a_alpha, float gbuffer_b_red, uint model, float3 base_color) {
  const float s = saturate(gbuffer_a_alpha);
  const float dielectric = max(0.0, min(s < 2.0 / 3.0 ? s * 0.06 : s * 0.36 - 0.2, 0.16));
  const float metallic = GameMetallic(gbuffer_b_red, model);
  return dielectric + metallic * (base_color - dielectric);
}

// The game's fit of GGX's single-scattering directional albedo with Fresnel 1 (E) and its Fresnel term (Bias): the
// split sum's DFG = F0 (E - Bias) + Bias. `nov` as the composite takes it: max(1e-5, |N.V|).
void GameDfgFit(float roughness, float nov, out float e, out float bias) {
  const float r = max(0.04, roughness);
  const float x = saturate((r * nov + 0.0266916) / (nov + 0.466495) * exp2(nov / r * log2(r)));
  e = max(1e-6, 1 - x);
  const float m = 1 - nov, m2 = m * m;
  bias = m2 * m2 * m * exp2(r * log2(2.36651 * exp2(r * 4.7703 * log2(nov)) + 0.0387332));
}

// The multiple-scattering compensation the game multiplies its specular by (Turquin 2019, "Practical
// multiple-scattering compensation for microfacet models"): 1 + F0 (1 - E) / E, E GGX's single-scattering directional
// albedo with Fresnel 1. The game takes E from its fit, which is up to 6% high at grazing angles (2026-11-23, against
// GgxAlbedoQuadrature); the reference takes the quadrature's.
float3 MultiScatterCompensation(float3 f0, float e) { return 1 + f0 * ((1 - e) / max(e, 1e-6)); }
float3 GameSpecularFactor(float3 f0, float roughness, float nov) {
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  return saturate((1 + f0 * ((1 - e) / e)) * (f0 * (e - bias) + bias));
}

#endif
