// How far over a pixel's surface its rays start (docs/recon.md, "Our copy before the drawn surface").
//
// Our scene holds the environment at the detail the game had streamed in when we last copied it. While the game streams
// that is a second or more behind what it draws: a wall of ours stands centimetres to metres before the one in the
// picture, and every ray from the picture's wall ends in ours at once. No sun, no lamps, no sky: black shapes on the
// walls and quays of a harbour, for as long as the copy waits for its turn.
//
// The picture tells them apart: nothing stands between the camera and what it shows. Whatever opaque part of our
// environment the camera's own ray meets just before the surface is an older copy of it, or a thing the game does not
// draw there, and the pixel's rays start over that: as much higher along the surface's normal as brings them over the
// face met; or, where that place is itself behind the face (the side of a ledge, the reveal of a window our copy has
// closed), where the camera's ray met it. Ours behind the drawn surface asks for nothing: the rays start in the open.
//
// A coarse copy also has slivers and folds that are a few pixels wide: a leftover triangle standing on the wall like a
// fin, the crease between two faces. A pixel's rays start as high as the camera's ray met those, and the rest of the
// fin beside that place still hides half the sky: a thin dark line across the wall. So the lifts are taken in two
// halves. LiftRays finds each pixel's own; SpreadLifts looks at those round it, and where they jump within a few pixels
// both sides of the jump start over the higher one's top. Something taller than those few pixels keeps its foot: the
// shade there fades over its whole height, and a bright rim along it would show more.
//
// Nearly everywhere our copy is as the game draws it and there is nothing to find. So one pixel in four of a group asks
// first, others in every frame (asks_first.hlsli), and the rest only where one of those found something, or where the
// view before had a lift within 8 pixels. What is a few pixels small is found within four frames of its coming into
// view, and kept from then on. (Another view's lifts, or none, in the buffer: a group or two asks in vain.)
//
// Once a view, a byte a pixel (ray_lift.h) in the scene fit's buffer, which every pass that lights the view has bound:
// surface_rays.hlsli's OverOurs reads it. Characters and props are drawn from the game's own buffers of the frame and
// are never out of step, so only the environment is asked.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);      // the scene depth's depth plane (reverse Z): the game's descriptors
Texture2D<float4> GBufferA : register(t1);  // world normal * 0.5 + 0.5
Texture2D<float4> GBufferB : register(t2);  // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);  // alpha.hlsli (declared for its functions: no cut-out surface is asked here)
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
RWByteAddressBuffer Fit : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {
  uint alpha_records;  // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint frame;  // asks_first.hlsli
};

#include "alpha.hlsli"
#include "asks_first.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"

static const uint kStatic = 0x02;  // InstanceMask bit of the environment alone (draws.hpp)
static const uint kTwoSidedFoliage = 6;  // Unreal's shading model (G-buffer B)
// The lowest face that any of our rays starts under, in cm and a part of the surface's distance from the camera: the
// ambient occlusion's start (screen_pass.hpp, kDefaultAoBias and kDefaultAoScale; the lamps' is higher,
// light_origin.hlsli). The highest is ray_lift.h's.
static const float kLeast = 0.1, kLeastPart = 0.0001;

// A pixel's surface, and how far before it on the camera's ray a face of ours counts.
struct Drawn {
  float3 surface, to_camera, v, n;  // v: to the camera; n: the shading normal, which all our passes have at hand
  float device_z, least, reach;
};

bool DrawnAt(int2 pixel, out Drawn d) {
  d = (Drawn)0;
  d.device_z = Depth.Load(int3(pixel, 0));
  if (!(d.device_z > 0)) return false;  // the sky
  // Leaves stir and strands are cards: what stands before those is no copy of theirs.
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
  if (model == kGameHair || model == kTwoSidedFoliage) return false;
  d.surface = SurfaceAt(pixel, d.device_z);
  d.to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - d.surface;
  const float distance = length(d.to_camera);
  d.v = d.to_camera / max(distance, 1e-3);
  d.n = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), d.v);
  d.least = kLeast + kLeastPart * distance;
  const float highest = clamp(FF7RT_RAY_LIFT_PART * distance, FF7RT_RAY_LIFT_NEAR, FF7RT_RAY_LIFT_FAR);
  d.reach = min(highest / max(dot(d.n, d.v), FF7RT_RAY_LIFT_SLOPE), 0.5 * distance);
  return true;
}

// Over what stands `toward` before the surface on the camera's ray: along the shading normal, its height by the
// surface's own plane (`g`: that plane's normal).
uint UpBy(Drawn d, float3 g, float toward) {
  return RayLiftCode(toward * saturate(dot(d.v, g)) / max(dot(d.n, g), 0.5));
}

// The same where that place is in the open: a straight line there from the camera's ray, where it is just before the
// thing, meets nothing. Else that place on the camera's ray itself.
uint LiftOver(Drawn d, float3 g, float toward) {
  const uint code = UpBy(d, g, toward);
  const float clear = toward + d.least;
  const float3 open = d.surface + d.v * clear, across = d.surface + d.n * RayLiftCm(code) - open;
  const float span = length(across);
  if (span > 1e-3) {
    RayDesc line_to;
    line_to.Origin = open;
    line_to.Direction = across / span;
    line_to.TMin = 0;
    line_to.TMax = span;
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> between;
    between.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, kStatic, line_to);
    between.Proceed();
    if (between.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return FF7RT_RAY_LIFT_TOWARD_CAMERA | RayLiftCode(clear);
  }
  return code;
}

uint LiftOf(int2 pixel) {
  Drawn d;
  if (!DrawnAt(pixel, d)) return 0;
  RayDesc seen;
  seen.Origin = d.surface + d.v * d.reach;
  seen.Direction = -d.v;
  seen.TMin = 0;
  seen.TMax = d.reach - d.least / max(dot(d.n, d.v), FF7RT_RAY_LIFT_SLOPE);
  if (!(seen.TMax > 0)) return 0;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> met;
  met.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, seen);
  met.Proceed();
  if (met.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0;
  float toward = d.reach - met.CommittedRayT();  // from the surface to the face, along the camera's ray
  bool front = met.CommittedTriangleFrontFace();
  if (!front) {  // (a face the game culls: the back of a wall the camera looks through may hide the copy itself)
    seen.TMin = met.CommittedRayT();
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_CULL_BACK_FACING_TRIANGLES> copy;
    copy.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_CULL_BACK_FACING_TRIANGLES, kStatic, seen);
    copy.Proceed();
    if (copy.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      toward = d.reach - copy.CommittedRayT();
      front = true;
    }
  }
  const float3 g = GeometricNormal(pixel, d.device_z, d.surface, d.n, d.to_camera);
  // (What is seen from behind has the surface on its open side.)
  return front ? LiftOver(d, g, toward) : UpBy(d, g, toward);
}

groupshared uint g_words[16];  // the group's 8 x 8 bytes, two words a row
groupshared uint g_lifted, g_before;

void Keep(uint2 at, uint code) {
  InterlockedOr(g_words[at.y * 2 + (at.x >> 2)], code << ((at.x & 3u) * 8));
}

// Word `i` of the group's into the view's lifts that begin at `first`.
void StoreWord(uint first, uint2 group, uint i) {
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint row = FF7RT_RAY_LIFTS_ROW(size.x);
  const uint2 word = uint2(group.x * 2 + (i & 1u), group.y * 8 + (i >> 1));
  if (word.x < row && word.y < size.y) Fit.Store((first + word.y * row + word.x) * 4, g_words[i]);
}

// The lifts found round a group: its own 8 x 8 pixels and the spread on every side, six words a row.
static const uint kRound = 8 + 2 * FF7RT_RAY_LIFT_SPREAD, kRoundRow = kRound / 4;

// Three words of the view before's lifts, as SpreadLifts left them, in and round the group: `i` below 2 * kRound. (Past
// the picture's edge others' words: they are asked for in vain.)
uint LiftsBefore(uint2 size, uint2 group, uint i) {
  const int2 word = int2(group) * int2(2, 8) - int2(FF7RT_RAY_LIFT_SPREAD / 4, FF7RT_RAY_LIFT_SPREAD) +
                    int2((i & 1u) * 3u, i >> 1);
  const uint row = FF7RT_RAY_LIFTS_ROW(size.x);
  if (word.y < 0 || word.y >= int(size.y)) return 0;
  const uint3 found = Fit.Load3((FF7RT_RAY_LIFTS_AT(size.x, size.y) + word.y * row + uint(max(word.x, 0))) * 4);
  return found.x | found.y | found.z;
}

void Ask(uint2 at) {
  const uint code = LiftOf(int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(at));
  if (code == 0) return;
  Keep(at & 7u, code);
  InterlockedAdd(g_lifted, 1);
}

[numthreads(8, 8, 1)] void LiftRays(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint i : SV_GroupIndex) {
  if (i < 16) g_words[i] = 0;
  if (i == 0) g_lifted = g_before = 0;
  GroupMemoryBarrierWithGroupSync();
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const bool shown = all(id.xy < size), first = AsksFirst(id.xy, frame);
  if (i < 2 * kRound && LiftsBefore(size, group.xy, i) != 0) InterlockedOr(g_before, 1u);
  if (shown && first) Ask(id.xy);
  GroupMemoryBarrierWithGroupSync();
  const bool more = (g_lifted | g_before) != 0;
  GroupMemoryBarrierWithGroupSync();  // (before the rest add to g_lifted)
  if (shown && !first && more) Ask(id.xy);
  GroupMemoryBarrierWithGroupSync();
  if (i < 16) StoreWord(FF7RT_RAY_LIFTS_FOUND_AT(size.x, size.y), group.xy, i);
  uint before;
  if (i == 0 && g_lifted != 0) Fit.InterlockedAdd(FF7RT_RAY_LIFTS_SUM * 4, g_lifted, before);
}

// The second half.
groupshared uint g_round[kRoundRow * kRound];  // the lifts found round a group
groupshared uint g_any;

uint FoundAt(int2 at) {  // from the group's first pixel
  const uint2 p = uint2(at + FF7RT_RAY_LIFT_SPREAD);
  return (g_round[p.y * kRoundRow + (p.x >> 2)] >> ((p.x & 3u) * 8)) & 0xFFu;
}

static const int2 kWays[8] = {int2(1, 0), int2(1, 1), int2(0, 1), int2(-1, 1),
                              int2(-1, 0), int2(-1, -1), int2(0, -1), int2(1, -1)};
// A jump of the lifts matters from this part of the way between the two pixels on: less shades a thirtieth at most.
static const float kSteep = 0.25;

uint SpreadOf(int2 pixel, int2 at) {
  const uint found = FoundAt(at);
  bool differ = false;
  uint ring, k;
  [unroll] for (ring = 1; ring <= FF7RT_RAY_LIFT_SPREAD; ring *= 2)
    [unroll] for (k = 0; k < 8; ++k) differ = differ || FoundAt(at + kWays[k] * int(ring)) != found;
  if (!differ) return found;
  Drawn d;
  if (!DrawnAt(pixel, d)) return 0;
  const float3 g = GeometricNormal(pixel, d.device_z, d.surface, d.n, d.to_camera);
  // A lift's height over the surface's plane, by this pixel's normals for the others' too.
  const float up = max(dot(d.n, g), 0.5), along = saturate(dot(d.v, g));
  const float own = found == 0 ? 0 : RayLiftCm(found) * ((found & FF7RT_RAY_LIFT_TOWARD_CAMERA) != 0 ? along : up);
  float top = own, width = 0;
  [loop] for (ring = 1; ring <= FF7RT_RAY_LIFT_SPREAD; ring *= 2)
    [loop] for (k = 0; k < 8; ++k) {
      const uint code = FoundAt(at + kWays[k] * int(ring));
      if (code == found) continue;
      const float height = code == 0 ? 0 : RayLiftCm(code) * ((code & FF7RT_RAY_LIFT_TOWARD_CAMERA) != 0 ? along : up);
      const int2 there = pixel + kWays[k] * int(ring);
      const float device_z = Depth.Load(int3(there, 0));
      if (!(device_z > 0)) continue;
      const float apart = length(SurfaceAt(there, device_z) - d.surface);
      // Steep, and no taller than the pixels looked at are wide on the surface, this way.
      if (abs(height - own) > kSteep * apart && max(height, own) * ring <= FF7RT_RAY_LIFT_SPREAD * apart) {
        top = max(top, height);
        width = max(width, apart / ring);
      }
    }
  if (!(width > 0)) return found;
  // A pixel's width higher than the highest seen: the thing ends somewhere between two of the camera's rays.
  return LiftOver(d, g, min((top + width) / max(along, 0.05), d.reach));
}

[numthreads(8, 8, 1)] void SpreadLifts(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID,
                                       uint i : SV_GroupIndex) {
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint row = FF7RT_RAY_LIFTS_ROW(size.x), first = FF7RT_RAY_LIFTS_FOUND_AT(size.x, size.y);
  if (i < 16) g_words[i] = 0;
  if (i == 0) g_any = 0;
  GroupMemoryBarrierWithGroupSync();
  [loop] for (uint w = i; w < kRoundRow * kRound; w += 64) {
    const int2 word = int2(group.xy) * int2(2, 8) - int2(FF7RT_RAY_LIFT_SPREAD / 4, FF7RT_RAY_LIFT_SPREAD) +
                      int2(w % kRoundRow, w / kRoundRow);
    uint found = 0;
    if (all(word >= 0) && word.x < int(row) && word.y < int(size.y)) found = Fit.Load((first + word.y * row + word.x) * 4);
    g_round[w] = found;
    if (found != 0) InterlockedOr(g_any, 1u);
  }
  GroupMemoryBarrierWithGroupSync();
  if (g_any != 0 && all(id.xy < size)) {
    const uint code = SpreadOf(int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + int2(id.xy), int2(id.xy & 7u));
    if (code != 0) Keep(id.xy & 7u, code);
  }
  GroupMemoryBarrierWithGroupSync();
  if (i < 16) StoreWord(FF7RT_RAY_LIFTS_AT(size.x, size.y), group.xy, i);
}
