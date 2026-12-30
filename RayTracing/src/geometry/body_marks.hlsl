// Which pixels are a character's strands though the game does not shade them as hair (docs/recon.md, "Hair under our
// lights"): brows, lashes and stubble, which it draws as ordinary surfaces, as it does a wall, and fur, which it draws
// as cloth. Nothing in the G-buffer says so. Our scene does: the camera's own ray meets a character's cut-out section
// at the drawn depth, and its mask is torn there (alpha.hlsli). So is what the strands lie on, seen between them: any
// light on its way there comes through them.
//
// Most of a view has no character in it. One pixel in four of a group asks first whether something that moves stands
// where the game drew the surface, others in every frame (asks_first.hlsli); its strands are looked for in the whole
// group where one of them says so, or where the view before had a mark.
//
// Once a view, a bit a pixel, behind the verdict in the scene fit's buffer (scene_fit.hpp), which every pass that lights
// the view has bound: surface_rays.hlsli's BodyPixel reads them. A pixel marked in vain costs a few rays, no more.
//
// Beside it, where the light draw has the game's base colour bound, a second bit: a surface so bright that the noise of
// its bounced light is seen (Bright). A character's gets more rays (path_indirect.hlsl, PathIndirectChar).
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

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
  uint frame;       // asks_first.hlsli
};

#include "lighting/alpha.hlsli"
#include "indirect/asks_first.hlsli"
#include "lighting/game_surface.hlsli"
#include "indirect/ray_lift.h"
#include "gpu/view_point.hlsli"

static const uint kDynamic = 0x04;  // InstanceMask bit of the characters and props (draws.hpp)
static const float kOver = 3.0;     // cm before the drawn surface that strands may lie
// A character stands in our scene as the game draws it: how far off the drawn depth its surface may be met, in cm and
// a part of its distance from the camera.
static const float kSame = 0.1, kSamePart = 0.0002;

// The camera's ray through a pixel, from kOver before the drawn surface to `same` behind it; false where nothing is
// drawn that may be strands.
bool RayAt(int2 pixel, out RayDesc ray, out float same) {
  ray = (RayDesc)0;
  same = 0;
  if (!MayBeStrands(uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u)) return false;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;  // reverse Z: 0 is the sky
  const float3 surface = SurfaceAt(pixel, device_z);
  const float3 way = surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float away = max(length(way), 1e-3);
  same = kSame + kSamePart * away;
  ray.Direction = way / away;
  ray.Origin = surface - ray.Direction * kOver;
  ray.TMin = 0;
  ray.TMax = kOver + same;
  return true;
}

// Whether anything that moves is there, solid or not.
bool OfBody(int2 pixel) {
  RayDesc ray;
  float same;
  if (!RayAt(pixel, ray, same)) return false;
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kDynamic, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

bool OfStrands(int2 pixel) {
  RayDesc ray;
  float same;
  if (!RayAt(pixel, ray, same)) return false;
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

groupshared uint g_bits[FF7RT_BODY_MARKS_GROUP_ROWS], g_bright[FF7RT_BODY_MARKS_GROUP_ROWS];  // a word a row
groupshared uint g_body;

[numthreads(32, FF7RT_BODY_MARKS_GROUP_ROWS, 1)] void MarkBodies(uint3 id : SV_DispatchThreadID,
                                                                 uint3 group : SV_GroupID,
                                                                 uint3 at : SV_GroupThreadID) {
  if (at.x == 0) g_bits[at.y] = g_bright[at.y] = 0;
  if (all(at.xy == 0)) g_body = 0;
  if (all(id.xy == 0)) Fit.Store(FF7RT_RAY_LIFTS_HEAD * 4, lifts_head);
  GroupMemoryBarrierWithGroupSync();
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint row = FF7RT_BODY_MARKS_ROW(size.x), word = id.y * row + group.x;
  const bool shown = all(id.xy < size);
  const int2 pixel = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(id.xy);
  if (at.x == 0 && group.x < row && id.y < size.y && Fit.Load((FF7RT_BODY_MARKS_AT + word) * 4) != 0)
    InterlockedOr(g_body, 1u);
  if (shown && AsksFirst(id.xy, frame) && OfBody(pixel)) InterlockedOr(g_body, 1u);
  GroupMemoryBarrierWithGroupSync();
  if (shown) {
    if (g_body != 0 && OfStrands(pixel)) InterlockedOr(g_bits[at.y], 1u << at.x);
    if (lifts_head != 0 && Bright(pixel)) InterlockedOr(g_bright[at.y], 1u << at.x);
  }
  GroupMemoryBarrierWithGroupSync();
  if (at.x != 0 || group.x >= row || id.y >= size.y) return;
  Fit.Store((FF7RT_BODY_MARKS_AT + word) * 4, g_bits[at.y]);
  if (lifts_head != 0) Fit.Store((FF7RT_BRIGHT_MARKS_AT(size.x, size.y) + word) * 4, g_bright[at.y]);
}
