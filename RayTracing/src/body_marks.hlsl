// Which pixels the game draws on a character's skin as ordinary surfaces: brows, lashes, stubble (docs/recon.md, "Hair
// under our lights"). They are of shading model 1, as a wall or a coat is, and nothing in the G-buffer says whose they
// are. The skin round them does: such a pixel has skin or an eye among twelve pixels 2, 6 and 14 away, no more than 2 cm
// nearer or farther. Farther off than a brow is wide on screen the question is not asked.
//
// Once a view, a bit a pixel, behind the verdict in the scene fit's buffer (scene_fit.hpp), which every pass that lights
// the view has bound: surface_rays.hlsli's BodyPixel reads them. Each pass had looked for itself, at 0.1 ms a time.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);  // the scene depth's depth plane (reverse Z) and G-buffer B: the game's
Texture2D<float4> GBufferB : register(t1);
RWByteAddressBuffer Fit : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};

#include "body_marks.h"
#include "game_surface.hlsli"
#include "view_point.hlsli"

static const float kWidestPixel = 1.0;  // cm of the surface a pixel spans: a brow is some 1.2 cm high
static const float kOnSkin = 2.0;       // cm between the distances of the two from the camera

static const int2 kRound[12] = {int2(2, 0),  int2(-2, 0),  int2(0, 2),  int2(0, -2),  int2(4, 4),  int2(-4, 4),
                                int2(4, -4), int2(-4, -4), int2(14, 0), int2(-14, 0), int2(0, 14), int2(0, -14)};

uint Model(int2 pixel) { return uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u; }

bool DrawnOnSkin(int2 pixel, int2 low, int2 high) {
  if (Model(pixel) != kGameDefaultLit) return false;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;  // reverse Z: 0 is the sky
  const float3 surface = SurfaceAt(pixel, device_z);
  if (length(SurfaceAt(pixel + int2(1, 0), device_z) - surface) > kWidestPixel) return false;
  const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float away = length(surface - eye);
  bool found = false;
  [loop] for (uint i = 0; i < 12 && !found; ++i) {
    const int2 p = clamp(pixel + kRound[i], low, high);
    if (FineDiffuse(Model(p))) found = abs(length(SurfaceAt(p, Depth.Load(int3(p, 0))) - eye) - away) < kOnSkin;
  }
  return found;
}

groupshared uint g_bits;

[numthreads(32, 1, 1)] void MarkBodies(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID,
                                       uint x : SV_GroupIndex) {
  if (x == 0) g_bits = 0;
  GroupMemoryBarrierWithGroupSync();
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const int2 low = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  if (id.x < size.x && id.y < size.y && DrawnOnSkin(low + int2(id.xy), low, low + int2(size) - 1))
    InterlockedOr(g_bits, 1u << x);
  GroupMemoryBarrierWithGroupSync();
  const uint row = FF7RT_BODY_MARKS_ROW(size.x);
  if (x == 0 && group.x < row && id.y < size.y) Fit.Store((FF7RT_BODY_MARKS_AT + id.y * row + group.x) * 4, g_bits);
}
