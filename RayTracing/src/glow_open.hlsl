// Stage 7 item 6 (docs/plan.md, src/glow.hlsl): how open each glow piece's sides are, after GlowPieces in the find.
//   GlowOpen (64): a group a piece made (the work buffer's header), a lane a ray (session 110: a thread a piece, its
//                  rays in turn, took 0.059 ms on 9367): FF7RT_GLOW_OPEN_RAYS rays from its centre into each side,
//                  along its axis, against it and across it (a fixed pattern: cosine-weighted round the axis and its
//                  opposite, within 27 degrees of the plane across it), the environment alone, each triangle taken as
//                  opaque, out to its radius (at most FF7RT_GLOW_OPEN_REACH): a side's share of rays that meet nothing
//                  is how open it is (+64 in the piece, glow_shared.h). The lights' tree weighs a piece by its most
//                  open side (glow::BuildTree: a point's walk), the light it gives stays whole. Session 110: capture
//                  9367 holds two 4 m glowing discs 8 cm under the deck (a strip of one shows at the frame's edge), 86%
//                  of the found glow; on the deck over them nearly every pick fell on a disc and its shadow ray failed:
//                  half the reference's glow there.
// Bindings (src/glow.cpp): the scene t5 (its TLAS), the work buffer u0, the View b1 (its PreViewTranslation).
// SPDX-License-Identifier: MIT

#include "glow_shared.h"
#include "view_layout.h"

RaytracingAccelerationStructure Scene : register(t5);
RWByteAddressBuffer Work : register(u0);
cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};

static const uint kEnvironmentMask = 0x02;  // InstanceMask bit of the environment alone (draws.hpp)

// An orthonormal basis round the unit `n`.
void Basis(float3 n, out float3 t, out float3 b) {
  const float s = n.z >= 0 ? 1.0 : -1.0;
  const float a = -1.0 / (s + n.z);
  const float c = n.x * n.y * a;
  t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
  b = float3(c, s + n.y * n.y * a, -n.y);
}

// Whether a ray from `origin` along `direction` meets the environment within `reach` cm.
bool Closed(float3 origin, float3 direction, float reach) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0.5;
  ray.TMax = reach;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> query;
  query.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE, kEnvironmentMask, ray);
  query.Proceed();
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

#if 3 * FF7RT_GLOW_OPEN_RAYS > 64
#error GlowOpen traces a piece's rays a lane each
#endif

groupshared uint g_open[3];

[numthreads(64, 1, 1)] void GlowOpen(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint made = min(Work.Load(8), FF7RT_GLOW_MAX_PIECES);
  if (group.x >= made) return;  // (the same for the whole group, as the next return)
  const uint piece = FF7RT_GLOW_OUT_AT + group.x * FF7RT_GLOW_PIECE_BYTES;
  const float4 centre = asfloat(Work.Load4(piece));        // world, its radius
  const float3 axis = asfloat(Work.Load3(piece + 32));      // unit
  const float3 origin = centre.xyz + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float reach = clamp(centre.w, 5.0, FF7RT_GLOW_OPEN_REACH);
  if (!all(isfinite(origin)) || !all(isfinite(axis)) || !(dot(axis, axis) > 0.5)) return;
  if (lane < 3) g_open[lane] = 0;
  GroupMemoryBarrierWithGroupSync();
  if (lane < 3 * FF7RT_GLOW_OPEN_RAYS) {
    const uint side_of = lane / FF7RT_GLOW_OPEN_RAYS, i = lane % FF7RT_GLOW_OPEN_RAYS;
    float3 t, b;
    Basis(axis, t, b);
    const float u = (i + 0.5) / FF7RT_GLOW_OPEN_RAYS;
    const float phi = i * 2.39996323;  // the golden angle
    const float r = sqrt(u), z = sqrt(1 - u);
    const float3 side = r * cos(phi) * t + r * sin(phi) * b;
    const float tilt = (u * 2 - 1) * 0.5;  // across: within 27 degrees of the plane across the axis
    const float3 dir = side_of == 0   ? side + z * axis
                       : side_of == 1 ? side - z * axis
                                      : cos(phi) * t + sin(phi) * b + tilt * axis;
    if (!Closed(origin, normalize(dir), reach)) InterlockedAdd(g_open[side_of], 1u);
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane != 0) return;
  const float scale = 1.0 / FF7RT_GLOW_OPEN_RAYS;
  Work.Store4(piece + 64, uint4(asuint(g_open[0] * scale), asuint(g_open[1] * scale), asuint(g_open[2] * scale), 0));
}
