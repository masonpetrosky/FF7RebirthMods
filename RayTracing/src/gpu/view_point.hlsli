// The view's surface points from the scene depth, and their normals as the camera sees them. The includer declares the
// View's rows, `float4 ViewRows[FF7RT_VIEW_ROWS]` (view_layout.h).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_VIEW_POINT_HLSLI
#define FF7RT_VIEW_POINT_HLSLI

// The translated world point at clip space `ndc` (x right, y up) and device depth `device_z` (reverse Z).
float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD] +
                   ndc.y * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 1] +
                   device_z * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 2] +
                   ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 3];
  return h.xyz / h.w;
}

// The translated world point of a pixel's centre in the view rect at its device depth.
float3 SurfaceAt(int2 pixel, float device_z) {
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  return Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
}

// A shading normal on the side the camera sees, `v` the unit way to it. At an outline, and in grass that has the ground's
// normals, it can lean away from the camera (2-3% of the pixels outdoors: half of them by 6 degrees at the most, a tenth
// by more than 21). No surface is seen from there: it is bent back until it is square to the view, as at the outline.
// Until 2026-12-24 it was turned round, for the back faces of leaves, which the game has turned already. Such a pixel
// took the light of the other side: specks in grass, and bright threads down a dark limb.
float3 SeenNormal(float3 n, float3 v) {
  const float least = 0.02, nov = dot(n, v);
  return nov < least ? normalize(n + v * (least - nov)) : n;
}

#endif
