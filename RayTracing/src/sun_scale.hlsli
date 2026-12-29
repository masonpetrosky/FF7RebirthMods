// What the game leaves of its sun's light where the camera stands (docs/recon.md, "The sun's dimmers"): the fog region's
// scale (View_FogContextLightContext), by which the sun is off inside the Mythril Mine. With one region it is the whole
// view's. Of several, spheres round the camera, the game draws one a pixel by its blue noise, each as likely as the way to
// its surface along the pixel's ray is long. Here the mean of that draw: no noise of its own.
// The game's other scale, by which the artists take the sun off their cast for a shot (View_LightModifierDirectionalLight,
// on surfaces marked in G-buffer B's alpha byte), our light does not follow: the sun shines on whom it reaches. It is for
// our path tracing, which draws the sun in the game's place, and for our shadow rays, lost where there is none.
// Include after view_layout.h; the includer declares the View as `float4 ViewRows[FF7RT_VIEW_ROWS_SUN]`.
// sun_scale.hpp is the same on the CPU, for the light the sun's bounces take.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SUN_SCALE_HLSLI
#define FF7RT_SUN_SCALE_HLSLI

// For a surface seen from the camera along `direction`.
float SunScale(float3 direction) {
  const int regions = asint(ViewRows[FF7RT_ROW_FOG_CONTEXTS].y);
  if (regions < 1) return 1;
  if (regions == 1) return max(0.0, ViewRows[FF7RT_ROW_FOG_LIGHTS].x);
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
  return whole > 0 ? max(0.0, light / whole) : 1;
}

#endif
