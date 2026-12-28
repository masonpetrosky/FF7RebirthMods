// A saved scene from a camera of choice (tests/probes_view_test.cpp): what lights the first surface each pixel's ray
// meets, part by part, summed over many frames, with no denoiser. A capture shows a room from where the game's camera
// stood in that frame. This shows our light on the rest of it: the fire behind the camera, the lamps by the door.
//
// The light is the shipped passes': the sun and every lamp on that surface with a shadow ray each, the bounced light by a
// cosine ray as path_indirect.hlsl's LightScenery asks for it. Beside it the bake's level there, for what the game would
// show. Reflections are left out, and so is what the picture alone knows (G-buffers, the glow of windows and flames).
// Props and people stand where the capture has them.
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

// WorkBuf: where the camera stands (world, cm), its way ahead, to the right and up, a float4 each, the last two as long
// as the tangents of half the picture; then each pixel's parts, a float4 each: sums over its rays.
static const uint kPixelsAt = 64;
static const uint kColour = 0;  // the surface's diffuse colour; the rays
static const uint kSun = 1;     // the sun's light on it (E / pi, nits); the hits
static const uint kLamps = 2;   // the lamps'; how much of a metal it is
static const uint kRest = 3;    // the bounced light that is not the day's; the light its rays met a glow by
static const uint kDay = 4;     // and the day's, before it is raised for what is shown
static const uint kBake = 5;    // the bake's level there, how much daylight our scene brings, what the day is raised by
static const uint kWhere = 6;   // the point (world, cm)
static const uint kGlow = 7;    // what glows (the glow lights', where the test gives them)
static const uint kRoom = 8;    // the share of the bake's light that is shown over ours (the passes' `fill`), how much
                                // of its least light the room lacks, and how open the surface is near by
static const uint kSelf = 9;    // the surface's own glow, as the glow lights take it; what glows on its back alone
static const uint kParts = 10;

void Add(uint2 id, uint2 size, uint part, float4 value) {
  const uint at = kPixelsAt + ((id.y * size.x + id.x) * kParts + part) * 16;
  if (all(isfinite(value))) WorkBuf.Store4(at, asuint(asfloat(WorkBuf.Load4(at)) + value));
}

[numthreads(8, 8, 1)] void Main(uint3 id : SV_DispatchThreadID) {
  const uint2 size = uint2(out_pitch & 0xFFFFu, out_pitch >> 16);
  if (any(id.xy >= size) || !ProbesWork()) return;
  const uint frame = rays_and_frame >> 16;
  uint state = Hash(id.x * 0x8DA6B343u ^ Hash(id.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x51E3u)));
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float2 at = (float2(id.xy) + float2(Random(state), Random(state))) / float2(size) * 2 - 1;
  RayDesc ray;
  ray.Origin = asfloat(WorkBuf.Load3(0)) + pre;
  ray.Direction = normalize(asfloat(WorkBuf.Load3(16)) + at.x * asfloat(WorkBuf.Load3(32)) -
                            at.y * asfloat(WorkBuf.Load3(48)));
  ray.TMin = 0;
  ray.TMax = max_distance;
  const uint mask = kStatic | kDynamic;  // (as the pixels' rays in play)
  RayQuery<RAY_FLAG_NONE> query;
  TraceScene(query, ray, mask);
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    Add(id.xy, size, kColour, float4(0, 0, 0, 1));
    return;
  }
  const bool drawn = query.CommittedInstanceIndex() >= environment_instances;
  const float3 hit = ray.Origin + ray.Direction * query.CommittedRayT();
  const float3 normal = HitNormal(query, ray.Direction);
  const float3 glow = drawn ? HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex()) : 0;
  const bool front = query.CommittedTriangleFrontFace();
  float3 base;
  float metal;
  const float3 colour = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                        query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), base,
                                        metal);
  const float bias = HitLift(hit, ray.Origin, drawn);
  const float3 over = drawn ? hit + normal * bias : WallSafeOrigin(hit, normal, bias);
  const DayAt place = DayPlace(hit, 0.75 * normal, state);
  float3 sun = SunToward(place, normal);
  if (any(sun > 0) && !SunSeen(over, normal, 0.0, mask)) sun = 0;
  bool marked = false;
  const float3 lamps = LampsOverPi(hit, normal, dot(over - hit, normal), mask, pre, marked);
  const float3 glows = GlowsOverPi(hit, normal, over, mask, pre, true, state);
  float3 tangent, bitangent;
  Basis(normal, tangent, bitangent);
  const float u = Random(state), v = 2 * kPi * Random(state);
  const float3 direction =
      normalize(sqrt(u) * (cos(v) * tangent + sin(v) * bitangent) + sqrt(max(0.0, 1 - u)) * normal);
  // The same ray twice, without the day's light and with it.
  float3 bounced[2];
  float open = 1;
  const uint start = state;
  [loop] for (uint i = 0; i < 2; ++i) {
    float t;
    state = start;
    g_day_shown = i;
    bounced[i] = GatherRaySharcFast(over, direction, BounceSky(), state, t, mask, true, 8.0, false) - g_first_glow;
    open = FillOpen(t);
  }
  const RoomAt room = RoomRound(hit, normal);
  const bool baked = DayBaked(place);
  Add(id.xy, size, kColour, float4(colour, 1));
  Add(id.xy, size, kSun, float4(sun, 1));
  Add(id.xy, size, kLamps, float4(lamps, metal));
  Add(id.xy, size, kRest, float4(bounced[0], Luminance(g_first_glow)));
  Add(id.xy, size, kDay, float4(max(bounced[1] - bounced[0], 0), 0));
  Add(id.xy, size, kBake,
      float4(baked ? DayLevel(place, normal) : 0, DayBrings(place, normal), room.raise, baked));
  Add(id.xy, size, kWhere, float4(hit - pre, 0));
  Add(id.xy, size, kGlow, float4(glows, 0));
  Add(id.xy, size, kSelf, float4(front ? glow : 0, front ? 0 : Luminance(glow)));
  Add(id.xy, size, kRoom, float4(FillShare(room) * open, room.lacks, open, 0));
}
