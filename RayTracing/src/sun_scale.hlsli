// What the game leaves of its sun's light on a surface (docs/recon.md, "The sun's dimmers"): the rule of its own light
// shader, for our path tracing, which draws the sun in that shader's place, and for our shadow rays, which are lost where
// it draws none. Two scales multiply:
//   - the artists' dimmer (View_LightModifierDirectionalLight), on the surfaces marked for it: a bit of G-buffer B's
//     alpha byte;
//   - the fog region's (View_FogContextLightContext): the sun is off inside the Mythril Mine. With one region it is the
//     whole view's. Of several, spheres round the camera, the game draws one a pixel by its blue noise, each as likely as
//     the way to its surface along the pixel's ray is long. Here the mean of that draw: no noise of its own.
// Include after view_layout.h; the includer declares the View as `float4 ViewRows[FF7RT_VIEW_ROWS_SUN]`.
// sun_scale.hpp is the same on the CPU, for the light the sun's bounces take.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SUN_SCALE_HLSLI
#define FF7RT_SUN_SCALE_HLSLI

#include "game_surface.hlsli"  // SunDimmed

// By the fog regions, for a surface seen from the camera along `direction`.
float SunRegionScale(float3 direction) {
  const int regions = asint(ViewRows[FF7RT_ROW_FOG_CONTEXTS].y);
  if (regions < 1) return 1;
  if (regions == 1) return ViewRows[FF7RT_ROW_FOG_LIGHTS].x;
  float whole = 0, light = 0;
  [unroll] for (int i = 0; i < 4; ++i) {
    const float4 region = ViewRows[FF7RT_ROW_FOG_REGIONS + i];
    const float3 centre = region.xyz - ViewRows[FF7RT_ROW_WORLD_CAMERA_ORIGIN].xyz;
    const float along = dot(centre, direction), outside = dot(centre, centre) - region.w * region.w;
    const float root = along * along - outside;
    if (i >= regions || outside >= 0 || root < 0) continue;  // (the camera is not in it)
    const float half_way = sqrt(root), way = min(abs(along - half_way), abs(along + half_way));
    whole += way;
    light += way * ViewRows[FF7RT_ROW_FOG_LIGHTS + i].x;
  }
  return whole > 0 ? light / whole : 1;
}

// `material`: G-buffer B's alpha.
float SunScale(float material, float3 direction) {
  return max(0.0, SunRegionScale(direction) * (SunDimmed(material) ? ViewRows[FF7RT_ROW_SUN_MODIFIER].y : 1.0));
}

#endif
