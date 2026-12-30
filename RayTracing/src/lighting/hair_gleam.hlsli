// What is left of the game's light on hair where its highlight is no brighter than a strand's (direct_light.hlsli,
// HairGleam), for the masks of the lights that the game draws itself: they can only take a share of the whole.
// Include after direct_light.hlsli, with G-buffers A to D and the View bound.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_HAIR_GLEAM_HLSLI
#define FF7RT_HAIR_GLEAM_HLSLI

static const uint kHairSeen = 1u << 13;  // of the sun's and the lamps' flags: G-buffers C and D are bound

// `v` toward the camera, `l` toward the light, whose size counts for nothing here.
float HairKeeps(uint2 pixel, float3 v, float3 l) {
  const int3 at = int3(pixel, 0);
  GameSurface s = (GameSurface)0;
  s.n = normalize(GBufferA.Load(at).xyz * 2 - 1);
  s.v = v;
  s.gb = GBufferB.Load(at);
  s.gd = GBufferD.Load(at);
  s.model = kGameHair;
  s.diffuse_color = GBufferC.Load(at).rgb;
  float3 diffuse, specular;
  g_as_game = true;
  GameHairTerms(s, l, 1, 0, 0, 1, diffuse, specular);
  g_as_game = false;
  const float whole = dot(diffuse, kDirectLum) + specular.x;
  return whole > 0 ? (dot(diffuse, kDirectLum) + HairGleam(specular.x)) / whole : 1;
}

#endif
