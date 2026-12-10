// Stage 7 item 6 (docs/plan.md, src/glow.hpp): the glow lights' light at a point, the path-traced mode's (its pixels'
// diffuse light, path_indirect.hlsl; the bounce cache's update, probes.hlsl). Each glow light is a piece of a glowing
// prop (glow.hlsl): its section's glow, the sphere round its part of the prop's surface and its cell's box.
// A point walks the lights' tree (glow::BuildTree, glow_shared.h) from its root to one light, at each node taking a
// child by its importance there (GlowImportance, pbrt-v4's light bounds: its light over its distance, at the horizon
// of its sphere from the point's surface and of its cone of faces), and that light's traced light over the chance of
// its path is the estimate. A node's importance is 0 only where none of its lights can light the point, so the
// estimate is whole whatever the bounds' errors: they weigh the walk alone.
// The light reached is traced, not modelled: one direction at random in the cone of its sphere (uniform; from inside
// the sphere, cosine-weighted round `n`) to the nearest hit up to the sphere's far side, against the instances `mask`
// selects and the characters and props whatever the caller's mask (a housing, a shade, a table: the reference's glow
// is the nearest prop's). Where that hit is its section's front face (or a cut-out's kept face) inside its box, its
// glow is the radiance from there, the cosine over the direction's chance its weight. The boxes part a prop's surface
// between its pieces and each sphere holds what of it is in its box, so a point of a glowing surface is one light's.
// Session 110, capture 9367, each alone against the reference: a lantern 0.98, a section's 33 small fixtures 0.96.
// A shadow ray to a point of the piece gave the lantern 0.68 (on the ellipsoid of its shape) and 0.81 (inside it):
// the lantern's frame, base and housing stood in its way where the cone finds the glass that shows. Taken by sphere,
// not box, the discs' pieces (their spheres three deep) lit what is round them 2.2x. One light picked among a grid
// cell's 32 by a model of each one's light cost 2.2 ms at the tests' 1080p: each piece carried its prop's reach, and
// the grid's cells grew to 26 m with every light in each.
// No reach and no window at the point: a far light is included at its chance (the kept list's reach says which props
// it keeps, its fade brings them in and out).
// Include after albedo.hlsli and lamps.hlsli; the includer declares LampsIn (lamps.hlsli's), glow_count
// (ProbeConstants) and environment_instances (light_constants.hlsli's).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_GLOW_LIGHTS_HLSLI
#define FF7RT_GLOW_LIGHTS_HLSLI

#include "glow_shared.h"

static const uint kGlowMostSteps = 32u;  // (a tree of FF7RT_GLOW_MAX_LIGHTS split at medians: 10)

// A unit vector from two snorm16, x in the low half (octahedral: glow::BuildTree's).
float3 GlowOctDecode(uint v) {
  const float2 e = max(float2(int2(v << 16, v) >> 16) * (1.0 / 32767), -1.0);
  float3 d = float3(e, 1 - abs(e.x) - abs(e.y));
  const float t = saturate(-d.z);
  d.x += d.x >= 0 ? -t : t;
  d.y += d.y >= 0 ? -t : t;
  return normalize(d);
}

// A tree node's importance at `p` (world) with normal `n` (glow_shared.h's node: `sphere` its first 16 bytes, `rest`
// the next): its light over its squared distance, times the cosine of the least angle from `n` to its sphere and of
// the least angle from its cone (two-sided: or the cone's mirror) to `p` past its sphere's; 0 where either passes 90
// degrees. Inside its sphere, its light over its radius squared.
float GlowImportance(float4 sphere, uint4 rest, float3 p, float3 n) {
  const float3 to = sphere.xyz - p;
  const float d2 = dot(to, to), r2 = sphere.w * sphere.w;
  const float light = asfloat(rest.x);
  if (!(d2 > r2)) return light / max(r2, 1.0);
  const float inv_d = rsqrt(d2);
  const float3 l = to * inv_d;
  const float sin_b = sphere.w * inv_d, cos_b = sqrt(saturate(1 - sin_b * sin_b));
  const float cos_i = dot(n, l), sin_i = sqrt(saturate(1 - cos_i * cos_i));
  const float near_i = cos_i >= cos_b ? 1.0 : cos_i * cos_b + sin_i * sin_b;
  if (!(near_i > 0)) return 0;
  float near_o = 1;
  const float cos_o = asfloat(rest.z);
  if (cos_o > -1) {
    float cos_w = -dot(GlowOctDecode(rest.y), l);
    if ((rest.w & FF7RT_GLOW_TWO_SIDED) != 0) cos_w = abs(cos_w);
    const float sin_w = sqrt(saturate(1 - cos_w * cos_w)), sin_o = sqrt(saturate(1 - cos_o * cos_o));
    const bool within = cos_w >= cos_o;
    const float cos_x = within ? 1.0 : cos_w * cos_o + sin_w * sin_o;
    const float sin_x = within ? 0.0 : sin_w * cos_o - cos_w * sin_o;
    near_o = cos_x >= cos_b ? 1.0 : cos_x * cos_b + sin_x * sin_b;
    if (!(near_o > 0)) return 0;
  }
  return light * near_i * near_o / d2;
}

// The glow lights' irradiance at `hit` (translated world) with normal `n`, over pi: `pre` the View's PreViewTranslation
// (translated = world + pre), the traced ray from `origin` (off the surface) against the instances `mask` selects and
// the characters and props (environment_instances: light_constants.hlsli's, the TLAS's first prop).
float3 GlowsOverPi(float3 hit, float3 n, float3 origin, uint mask, float3 pre, inout uint state) {
  if (glow_count == 0) return 0;
  // The walk: from the root (the node after the lights) to a light, each child by its share of its pair's importance.
  const float3 p = hit - pre;  // (world)
  const uint tree = FF7RT_GLOW_LIGHTS_AT + glow_count * 64;
  const uint4 root = LampsIn.Load4(tree + 16);
  if (!(GlowImportance(asfloat(LampsIn.Load4(tree)), root, p, n) > 0)) return 0;
  uint child = root.w;
  float chance = 1;  // of the path so far
  [loop] for (uint step = 0; step < kGlowMostSteps && (child & FF7RT_GLOW_LEAF) == 0; ++step) {
    const uint at = tree + (child & FF7RT_GLOW_INDEX) * FF7RT_GLOW_NODE_BYTES;
    const uint4 rest_a = LampsIn.Load4(at + 16), rest_b = LampsIn.Load4(at + 16 + FF7RT_GLOW_NODE_BYTES);
    const float ia = GlowImportance(asfloat(LampsIn.Load4(at)), rest_a, p, n);
    const float ib = GlowImportance(asfloat(LampsIn.Load4(at + FF7RT_GLOW_NODE_BYTES)), rest_b, p, n);
    if (!(ia + ib > 0)) return 0;
    if (Random(state) * (ia + ib) < ia) {
      child = rest_a.w;
      chance *= ia / (ia + ib);
    } else {
      child = rest_b.w;
      chance *= ib / (ia + ib);
    }
  }
  if ((child & FF7RT_GLOW_LEAF) == 0 || !(chance > 0)) return 0;
  const uint light = child & FF7RT_GLOW_INDEX;
  // The light reached, traced: one direction in the cone of its sphere (from inside it, round `n`).
  const uint light_at = FF7RT_GLOW_LIGHTS_AT + light * 64;
  const float4 a = asfloat(LampsIn.Load4(light_at));       // its centre (world), 1 / its prop's reach
  const float4 b = asfloat(LampsIn.Load4(light_at + 16));  // its glow, its radius
  const float3 to = a.xyz + pre - origin;
  const float d2 = dot(to, to), r2 = b.w * b.w;
  float3 dir, t, bt;
  float weight;  // the direction's cosine over its chance
  if (d2 > r2) {
    const float3 w = to * rsqrt(d2);
    const float cos_max = sqrt(saturate(1 - r2 / d2));
    const float cos_t = 1 - Random(state) * (1 - cos_max), phi = 2 * kPi * Random(state);
    const float sin_t = sqrt(saturate(1 - cos_t * cos_t));
    Basis(w, t, bt);
    dir = cos_t * w + sin_t * (cos(phi) * t + sin(phi) * bt);
    weight = max(dot(n, dir), 0.0) * 2 * kPi * (1 - cos_max);
  } else {
    Basis(n, t, bt);
    const float u = Random(state), phi = 2 * kPi * Random(state);
    dir = sqrt(u) * (cos(phi) * t + sin(phi) * bt) + sqrt(1 - u) * n;
    weight = kPi;
  }
  if (!(weight > 0)) return 0;
  const float along = dot(to, dir);
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = dir;
  ray.TMin = 0;
  ray.TMax = along + sqrt(max(r2 - max(d2 - along * along, 0.0), 0.0));  // (its sphere's far side)
  if (!(ray.TMax > 0)) return 0;
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, mask | 0x04u, ray);  // (kDynamic: the characters and props)
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT || query.CommittedInstanceIndex() < environment_instances ||
      !(query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t))
    return 0;
  // Its own glowing surface, in its box: its section's (its key, glow.hpp) and its piece's part of it.
  const uint record = HitAlbedoRecord(query.CommittedInstanceID(), query.CommittedGeometryIndex());
  const uint slot = (LampsIn.Load(light_at + 56) - 1u) >> 6;
  if ((record >> 30) != kAlbedoKindSection || (record & 0x3FFFFFFFu) != slot) return 0;
  const uint box_at = FF7RT_GLOW_BOXES_AT + light * FF7RT_GLOW_BOX_BYTES;
  const float3 met = origin + dir * query.CommittedRayT() - pre;  // (world)
  if (any(met < asfloat(LampsIn.Load3(box_at))) || any(met > asfloat(LampsIn.Load3(box_at + 16)))) return 0;
  return b.xyz * (weight / (chance * kPi));
}

#endif
