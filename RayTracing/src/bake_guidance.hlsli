// SPDX-License-Identifier: MIT
#ifndef FF7RT_BAKE_GUIDANCE_HLSLI
#define FF7RT_BAKE_GUIDANCE_HLSLI

bool GameBake(float4 bake) { return bake.a > 0.0 && bake.a < 1.5; }

// Frame capture only. Isolate the original B (1) or SSR (2) with the renderer
// still running. Isolate the local cubemap (4) or omit metal guidance (6).
// The two square bits apply those controls only on the requested
// parity of 64x64 render pixels, useful on actors that never stand still.
uint BakeTest(uint tests, uint2 pixel) {
  const uint square = ((pixel.x >> 6) ^ (pixel.y >> 6)) & 1;
  return (tests & 48u) == 0 || (tests & (16u << square)) != 0 ? tests : 0;
}

// B is linear and pre-exposed. The world-space floor aligns open rays with the room's light.
// This last step keeps a surface's own baked light through cuts, missing materials and extreme
// samples. Scale the RGB difference as a unit so a bright ray cannot clip channels separately.
// No additive constant: a black bake stays black and a change in exposure scales both inputs alike.
// The markers keep our own output out of the next fit, even when SampleGI skips the pixel.
float4 DiffuseOutput(float4 bake, float3 traced, bool guided, bool path, uint test = 0, bool skin = false) {
  if (!guided) return float4(min(traced, 60000.0), 2.0);
  if (!GameBake(bake) || !all(isfinite(traced))) return bake;
  const float3 weights = float3(0.2126, 0.7152, 0.0722);
  const float3 base = max(bake.rgb, 0.0);
  const float3 delta = max(traced, 0.0) - base;
  const float level = dot(base, weights);
  if ((test & 1u) != 0) return float4(base, 3.0);
  const float change = dot(delta, weights);
  if ((test & 8u) != 0) {
    // Magenta where the estimate is below the bake, amber where above.
    return float4(change < 0 ? float3(.6, .02, .4) : float3(1, .65, .08), 3.0);
  }
  if (!(level > 0.0)) return float4(0, 0, 0, 3);
  // The last bounce can miss authored fill (especially on a moving set).
  // Limit the loss to 18% in RT, 25% in PT. A very bright hit can add 55% or 75%.
  // Separate the luminance shift from the colour of the bounce. Keep some of
  // the artist's tint even when an outdoor probe supplies a cool reflection.
  const float span = level + (change < 0.0 ? 1.4 : 0.8) * abs(change);
  // The game's subsurface pass filters light on skin before reconstruction.
  // A missing bounce otherwise darkens the lit side of a face more than the
  // shadow and flattens the pattern. Limit PT to -10% / +30% on these models.
  const float share = (path ? 0.60f : 0.44f) * (skin ? 0.40f : 1.0f) * level / span;
  const float3 same_tint = base * (change / level);
  return float4(min(base + share * lerp(same_tint, delta, 0.55), 60000.0), 3.0);
}

// Broad specular lobes carry authored room light too. Use the local reflection capture as
// the low-frequency term and let ray hits replace progressively more of it as the lobe
// narrows. Keep a ray on unpolished metal where the specular term carries the base colour.
// Materials with no ray contribution retain the game's complete SSR/capture blend.
float ReflectionShare(float roughness, float metallic) {
  const float gloss = 1.0 - smoothstep(0.10, 0.62, roughness);
  // A broad dielectric lobe can cover the room's soft lights even when no
  // corresponding emissive mesh is present. Keep that part of the local capture.
  const float dielectric = gloss * lerp(1.0, 0.30, smoothstep(0.10, 0.34, roughness));
  return lerp(dielectric, lerp(gloss, 1.0, 0.65), saturate(metallic));
}

// Metal lacks a diffuse lobe. Part of the local reflection is the room's authored light
// on the surface, even on fixed scenery. The same material should keep that light
// regardless of the mesh queue servicing it. A sharp mirror still gets the whole ray.
float MetalRayShare(float share, float roughness, float metallic) {
  const float broad = smoothstep(0.075, 0.245, roughness);
  return share * (1.0 - 0.80 * saturate(metallic) * broad);
}

// The composite adds the local capture times alpha - 2. Sky samples already use it, so
// carry the sky's GGX weight through too. That weight can exceed one in a single
// sample. Clipping it would darken the result after Ray Reconstruction.
float4 ReflectionOutput(float3 ray, float sky, float share) {
  return float4(min(max(ray, 0.0) * share, 60000.0), 3.0 + (sky - 1.0) * share);
}

#endif
