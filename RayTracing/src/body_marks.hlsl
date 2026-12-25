// Which pixels are a character's strands though the game does not shade them as hair (docs/recon.md, "Hair under our
// lights"): brows, lashes and stubble, which it draws as ordinary surfaces, as it does a wall, and fur, which it draws
// as cloth. Nothing in the G-buffer says so. Our scene does: the camera's own ray meets a character's cut-out section
// at the drawn depth, and its mask is torn there (alpha.hlsli). So is what the strands lie on, seen between them: any
// light on its way there comes through them.
//
// Once a view, a bit a pixel, behind the verdict in the scene fit's buffer (scene_fit.hpp), which every pass that lights
// the view has bound: surface_rays.hlsli's BodyPixel reads them. A pixel marked in vain costs a few rays, no more.
//
// Beside it, where the light draw has the game's base colour bound, a second bit: a surface so bright that the noise of
// its bounced light is seen (Bright). A character's gets more rays (path_indirect.hlsl, PathIndirectChar).
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);  // the scene depth's depth plane (reverse Z) and G-buffer B: the game's
Texture2D<float4> GBufferB : register(t1);
RaytracingAccelerationStructure Scene : register(t2);
ByteAddressBuffer Records : register(t3);  // alpha.hlsli
ByteAddressBuffer UvSoup : register(t4);
ByteAddressBuffer Masks : register(t5);
Texture2D<float4> GBufferC : register(t6);  // base colour (linear when loaded); read only where has_colour
RWByteAddressBuffer Fit : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};

cbuffer Constants : register(b0, space99) {
  uint alpha_records;  // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint lifts_head;  // ray_lift.h, FF7RT_RAY_LIFTS_HEAD: whether the view gets ray lifts and bright marks too
  uint has_colour;  // whether G-buffer C is bound
};

#include "alpha.hlsli"
#include "game_surface.hlsli"
#include "ray_lift.h"
#include "view_point.hlsli"

static const uint kDynamic = 0x04;  // InstanceMask bit of the characters and props (draws.hpp)
static const float kOver = 3.0;     // cm before the drawn surface that strands may lie
// A character stands in our scene as the game draws it: how far off the drawn depth its surface may be met, in cm and
// a part of its distance from the camera.
static const float kSame = 0.1, kSamePart = 0.0002;

bool OfStrands(int2 pixel) {
  if (!MayBeStrands(uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u)) return false;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;  // reverse Z: 0 is the sky
  const float3 surface = SurfaceAt(pixel, device_z);
  const float3 way = surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float away = max(length(way), 1e-3), same = kSame + kSamePart * away;
  RayDesc ray;
  ray.Direction = way / away;
  ray.Origin = surface - ray.Direction * kOver;
  ray.TMin = 0;
  ray.TMax = kOver + same;
  RayQuery<RAY_FLAG_CULL_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kDynamic, ray);
  while (query.Proceed()) {
    if ((query.CandidateInstanceContributionToHitGroupIndex() & 1u) == 0) continue;  // a prop's
    const CutOut cut = CutOutAt(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                                query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics());
    if (!cut.clothes || cut.texel.whole) continue;
    // A card's empty margin over the surface says nothing. At the drawn depth it does: the game drew a strand there
    // that is too thin for our mask.
    if (cut.texel.bare && query.CandidateTriangleRayT() < kOver - same) continue;
    query.Abort();
    return true;
  }
  return false;
}

// White cloth shows the grain of light that a dark coat hides, and Ray Reconstruction's older models leave it standing
// (docs/recon.md, "White cloth"). Skin and eyes have more rays already, hair takes its light by strands.
static const float kBright = 0.35;  // of the light that falls on it, what it gives back

bool Bright(int2 pixel) {
  const float4 b = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(b.a * 255)) & 15u;
  if (has_colour == 0 || !MayBeStrands(model)) return false;
  return dot(GBufferC.Load(int3(pixel, 0)).rgb, float3(0.2126, 0.7152, 0.0722)) * (1 - GameMetallic(b.r, model)) >
         kBright;
}

groupshared uint g_bits, g_bright;

[numthreads(32, 1, 1)] void MarkBodies(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID,
                                       uint x : SV_GroupIndex) {
  if (x == 0) g_bits = g_bright = 0;
  if (x == 0 && all(group.xy == 0)) Fit.Store(FF7RT_RAY_LIFTS_HEAD * 4, lifts_head);
  GroupMemoryBarrierWithGroupSync();
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x < size.x && id.y < size.y) {
    const int2 pixel = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(id.xy);
    if (OfStrands(pixel)) InterlockedOr(g_bits, 1u << x);
    if (lifts_head != 0 && Bright(pixel)) InterlockedOr(g_bright, 1u << x);
  }
  GroupMemoryBarrierWithGroupSync();
  const uint row = FF7RT_BODY_MARKS_ROW(size.x);
  if (x != 0 || group.x >= row || id.y >= size.y) return;
  const uint word = id.y * row + group.x;
  Fit.Store((FF7RT_BODY_MARKS_AT + word) * 4, g_bits);
  if (lifts_head != 0) Fit.Store((FF7RT_BRIGHT_MARKS_AT(size.x, size.y) + word) * 4, g_bright);
}
