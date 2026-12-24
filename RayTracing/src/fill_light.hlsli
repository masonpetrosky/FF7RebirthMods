// A share of the artists' light under ours (docs/recon.md, "One look").
//
// Our light falls where light falls: bright by the window and the fire, dark behind the stove. That is what makes a
// room look lit. But the game's artists lit its rooms with lights that stand nowhere in them, and our rays find none of
// those: under the sills of Kalm's inn there is a hundredth of what the picture was made for, and the eye sees a black
// hole there instead of a wall in the shade.
//
// So a part of what is shown, FillShare(), is the light the game has there (B, its bake), and the rest is ours. In the
// open and in the caves, where the two are about as bright, that changes next to nothing. In the inn it is what lies in
// the shadows. It has no direction worth the name, so our rays shade it: a surface gets as much of it as it is open
// near by (FillOpen), and it is dark under a table and in the folds of a coat.
//
// A plain mean of the two, for the noise of a few rays comes out of it as it went in, and it is there whole in the
// first frame of a new shot. Done where light is shown and never to light on its way: none raises itself from wall to
// wall. What a reflection shows of it: reflections.hlsl, ReflectRrOut.
// Include in probes_common.hlsli, after bake_light.hlsli and AmbientLeftAt.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_FILL_LIGHT_HLSLI
#define FF7RT_FILL_LIGHT_HLSLI

static const float kFillReach = 100;  // cm: what a ray meets nearer than this shades the fill, the nearer the more

float FillShare() { return asfloat(SkyLevelIn.Load(kFillAt)); }

// Whether B holds the game's own light: SampleGI's alpha is 1 on the surfaces it lights and 0 elsewhere, and all that we
// write there has a marker over it (2).
bool GameBake(float4 bake) { return bake.a > 0.0 && bake.a < 1.5; }

// How much of the fill comes along a ray that went `t` cm to what it met (under 0: it met nothing).
float FillOpen(float t) { return t < 0 ? 1 : saturate(t / kFillReach); }

// What the artists leave of their ambient light on a surface in this shot: they dim it on the things marked for that
// (G-buffer B's alpha byte: `material`), nearly to nothing in a flying cabin that they light by lamps.
float FillDim(float material) { return AmbientDimmed(material) ? asfloat(SkyLevelIn.Load(kFillDimAt)) : 1; }

// What a surface shows of the bounced light, for the game's composite (its marker 2): `ours` and B as it was, `bake`,
// both pre-exposed; `open` the mean of FillOpen over the surface's rays.
float4 ShownDiffuse(float4 bake, float3 ours, float open, float material) {
  const float share = GameBake(bake) ? FillShare() : 0;
  const float3 fill = max(bake.rgb, 0) * (open * FillDim(material));
  return float4(min(lerp(ours, fill, share) * BouncedLevel(), 60000.0), 2.0);
}

// How far a surface of this roughness is no mirror, 0 to 1: what it shows is the light round it, not things.
float BroadLobe(float roughness) { return smoothstep(0.10, 0.62, roughness); }

// The bounced light on a surface that a ray met (facing `n`, at the place `there`; `moving`: a character's or a
// prop's), for what shows it: a mirror as the eye sees it there, a rough surface as light on its way (g_mirror), and it
// has the rest of the artists' share and of the player's lift where it is shown itself (reflections.hlsl, ReflectRrOut).
float3 SeenLight(float3 light, DayAt there, float3 n, bool moving) {
  if (!(g_mirror > 0)) return light;
  const float share = DayBaked(there) ? FillShare() * g_mirror : 0;
  if (share > 0) light = lerp(light, DayLevel(there, n) * AmbientLeftAt(there.at, moving), share);
  return light * exp2(g_mirror * log2(max(BouncedLevel(), 1e-3)));
}

#endif
