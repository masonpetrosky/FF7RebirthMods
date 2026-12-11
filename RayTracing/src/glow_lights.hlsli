// Stage 7 item 6 (docs/plan.md, src/glow.hpp): the glow lights' light at a point, the path-traced mode's (its pixels'
// diffuse light, path_indirect.hlsl; the bounce cache's update, probes.hlsl). Each glow light is a piece of a glowing
// prop (glow.hlsl): its section's glow, the sphere round its part of the prop's surface and that part's box.
// A point walks the lights' tree (glow::BuildTree, glow_shared.h) from its root to one light, at each node taking a
// child by its importance there (GlowImportance: its light over its distance squared, times bounds of the cosines at
// the point's horizon and at its cone of faces, 0 where pbrt-v4's light bounds are and without their square roots),
// and that light's traced light over the chance of its path is the estimate. A node's importance is 0 only where none
// of its lights can light the point, so the estimate is whole whatever the bounds' errors: they weigh the walk alone.
// The light reached is traced, not modelled: one direction at random that meets its box, against the instances
// `mask` selects and the characters and props whatever the caller's mask (a housing, a shade, a table: the
// reference's glow is the nearest prop's). Where the ray's nearest hit is in the box and is its section's front face
// (or a cut-out's kept face), its glow is the radiance from there, the cosine over the direction's density its weight
// (GlowMeets). The boxes part a prop's surface between its pieces, so a point of a glowing surface is one light's.
// The direction (session 112): half the time toward a point at random in the box (padded to kGlowBoxLeast a side),
// else in the cone of its sphere (from inside the sphere, cosine-weighted round `n`); its density the mean of the two
// ways' (one sample of two strategies, the balance heuristic's). The cone alone found a thin piece (a strip, a ring
// on the floor) with few of its directions, each then worth many times the light: the ship's hall showed them as
// specks on Cloud running past the stools (63% more small ones in his part of the picture with the glow lights, two
// thirds of the excess on him; 20% with the box's way too: docs/plan.md). The box's way finds such a piece with most
// of its own; its density alone grows without bound near a piece (a distance squared over the piece's face), the
// mixture's weight is at most twice the cone's.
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
static const float kGlowBoxLeast = 1.0;  // cm: a flat piece's box sampled as this thick

// A random number in [0, 1) from PCG's high 23 bits by the float's bits (Random's integer to float conversion runs at
// a quarter of the rate: a walk takes one a step).
float GlowRandom(inout uint state) { return asfloat(0x3F800000u | (Pcg(state) >> 9)) - 1.0; }

// A cone's axis from three unorm10, x low (glow::BuildTree's AxisEncode: q / 511.5 - 1), by the float's bits (2 + q /
// 512): no conversion.
float3 GlowAxis(uint v) {
  const float3 f = asfloat((uint3(v << 13, v << 3, v >> 7) & 0x7FE000u) | 0x40000000u);
  return f * (512.0 / 511.5) - (1024.0 / 511.5 + 1.0);
}

// A tree node's importance at `p` (world) with normal `n` (glow_shared.h's node: `sphere` its first 16 bytes, `rest`
// the next): its light over its squared distance d^2, times saturate(cos_i + sin_b) and saturate(cos_w + cone +
// sin_b): cos_i the cosine from `n` to its centre, sin_b its radius over d, cos_w the cosine from its axis (two-sided:
// or the axis's mirror) to `p`, `cone` its cone's term (glow::BuildTree's: the sine of its half angle, 1 to 2 past 90
// degrees, with the axis's rounding). The first is 0 exactly where the least angle from `n` to its sphere passes 90
// degrees, the second only where the least angle from its cone to `p` past its sphere does (sin(a + b) <= sin a +
// sin b): pbrt-v4's light bounds' zeros without their square roots (four and a normalize a node: the walk's cost).
// Inside its sphere, its light over its radius squared.
float GlowImportance(float4 sphere, uint4 rest, float3 p, float3 n) {
  const float3 to = sphere.xyz - p;
  const float d2 = dot(to, to), r2 = sphere.w * sphere.w;
  const float light = asfloat(rest.x);
  if (!(d2 > r2)) return light / max(r2, 1.0);
  const float inv_d = rsqrt(d2), sin_b = sphere.w * inv_d;
  float cos_w = -dot(GlowAxis(rest.y), to) * inv_d;
  if ((rest.w & FF7RT_GLOW_TWO_SIDED) != 0) cos_w = abs(cos_w);
  return light * saturate(dot(n, to) * inv_d + sin_b) * saturate(cos_w + asfloat(rest.z) + sin_b) * (inv_d * inv_d);
}

// Where a direction `dir` from the origin enters the box [lo, hi] (relative to the origin; 0 from inside) and leaves
// it: t_out > t_in where it meets the box.
void GlowBoxSpan(float3 lo, float3 hi, float3 dir, out float t_in, out float t_out) {
  const float3 inv = 1.0 / select(abs(dir) > 1e-12, dir, select(dir >= 0, (float3)1e-12, (float3)-1e-12));
  const float3 t0 = lo * inv, t1 = hi * inv, near = min(t0, t1), far = max(t0, t1);
  t_in = max(max(near.x, near.y), max(near.z, 0.0));
  t_out = min(far.x, min(far.y, far.z));
}

// Whether the nearest hit from `origin` along `dir` within [0, tmax] is the glow light at `light_at`'s own surface,
// at `t_from` or after (its box's entry): its section's front face (or a cut-out's kept face) on a prop, against the
// instances `mask` selects and the characters and props.
bool GlowMeets(uint light_at, float3 origin, float3 dir, float t_from, float tmax, uint mask) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = dir;
  ray.TMin = 0;
  ray.TMax = tmax;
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
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT || query.CommittedRayT() < t_from ||
      query.CommittedInstanceIndex() < environment_instances ||
      !(query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t))
    return false;
  // Its own glowing surface: its section's (its key, glow.hpp).
  const uint record = HitAlbedoRecord(query.CommittedInstanceID(), query.CommittedGeometryIndex());
  const uint slot = (LampsIn.Load(light_at + 56) - 1u) >> 6;
  return (record >> 30) == kAlbedoKindSection && (record & 0x3FFFFFFFu) == slot;
}

// A glow light's sample at `hit` (translated world) with normal `n`: `pre` the View's PreViewTranslation (translated =
// world + pre), the walk from the tree's root to a light (`light`), then a direction `dir` from `origin` (off the
// surface; above: toward a point in its box or in the cone of its sphere, the box's way left out where `box_too` is
// false: the paired test's) and [t_in, t_out] its box along it. True where the direction meets the box over the
// horizon: `glow` is then the light it brings over pi, where the nearest hit in the box is the light's own surface and
// nothing stands before it (GlowMeets): its radiance times the direction's cosine over its chance.
bool GlowSample(float3 hit, float3 n, float3 origin, float3 pre, bool box_too, inout uint state, out uint light,
                out float3 dir, out float t_in, out float t_out, out float3 glow) {
  light = 0;
  dir = 0;
  t_in = t_out = 0;
  glow = 0;
  if (glow_count == 0) return false;
  // The walk: from the root (the node after the lights) to a light, each child by its share of its pair's importance.
  const float3 p = hit - pre;  // (world)
  const uint tree = FF7RT_GLOW_LIGHTS_AT + glow_count * 64;
  const uint4 root = LampsIn.Load4(tree + 16);
  if (!(GlowImportance(asfloat(LampsIn.Load4(tree)), root, p, n) > 0)) return false;
  uint child = root.w;
  float chance = 1;  // of the path so far
  [loop] for (uint step = 0; step < kGlowMostSteps && (child & FF7RT_GLOW_LEAF) == 0; ++step) {
    const uint at = tree + (child & FF7RT_GLOW_INDEX) * FF7RT_GLOW_NODE_BYTES;
    const uint4 rest_a = LampsIn.Load4(at + 16), rest_b = LampsIn.Load4(at + 16 + FF7RT_GLOW_NODE_BYTES);
    const float ia = GlowImportance(asfloat(LampsIn.Load4(at)), rest_a, p, n);
    const float ib = GlowImportance(asfloat(LampsIn.Load4(at + FF7RT_GLOW_NODE_BYTES)), rest_b, p, n);
    if (!(ia + ib > 0)) return false;
    if (GlowRandom(state) * (ia + ib) < ia) {
      child = rest_a.w;
      chance *= ia / (ia + ib);
    } else {
      child = rest_b.w;
      chance *= ib / (ia + ib);
    }
  }
  if ((child & FF7RT_GLOW_LEAF) == 0 || !(chance > 0)) return false;
  light = child & FF7RT_GLOW_INDEX;
  const uint box_at = FF7RT_GLOW_BOXES_AT + light * FF7RT_GLOW_BOX_BYTES;
  const float3 from = pre - origin;  // (a world point less the origin: translated, from the origin)
  const uint light_at0 = FF7RT_GLOW_LIGHTS_AT + light * 64;
  const float3 to = asfloat(LampsIn.Load3(light_at0)) + from;  // its centre
  const float r = asfloat(LampsIn.Load(light_at0 + 28));
  const float d2 = dot(to, to), r2 = r * r;
  const bool outside = d2 > r2;
  const float3 lo = asfloat(LampsIn.Load3(box_at)) + from, hi = asfloat(LampsIn.Load3(box_at + 16)) + from;
  const float3 middle = (lo + hi) * 0.5, half = max((hi - lo) * 0.5, kGlowBoxLeast * 0.5);  // the box sampled
  float3 w = 0;
  float cos_max = 0;
  if (outside) {
    w = to * rsqrt(d2);
    cos_max = sqrt(saturate(1 - r2 / d2));
  }
  const bool by_box = box_too && GlowRandom(state) < 0.5;
  if (by_box) {
    const float3 p = middle + half * (2 * float3(GlowRandom(state), GlowRandom(state), GlowRandom(state)) - 1);
    const float p2 = dot(p, p);
    if (!(p2 > 1e-8)) return false;
    dir = p * rsqrt(p2);
  } else {
    float3 t, bt;
    if (outside) {
      const float cos_t = 1 - GlowRandom(state) * (1 - cos_max), phi = 2 * kPi * GlowRandom(state);
      const float sin_t = sqrt(saturate(1 - cos_t * cos_t));
      Basis(w, t, bt);
      dir = cos_t * w + sin_t * (cos(phi) * t + sin(phi) * bt);
    } else {
      Basis(n, t, bt);
      const float u = GlowRandom(state), phi = 2 * kPi * GlowRandom(state);
      dir = sqrt(u) * (cos(phi) * t + sin(phi) * bt) + sqrt(1 - u) * n;
    }
  }
  const float cos_n = dot(n, dir);
  if (!(cos_n > 0)) return false;
  GlowBoxSpan(lo, hi, dir, t_in, t_out);  // (the piece's own box: GlowMeets's span)
  if (!(t_out > t_in)) return false;
  // The direction's density: the cone's (uniform in it; from inside the sphere cosine-weighted), and with the box's
  // way the mean of it and the box's (a point uniform in its volume: the span's t cubed over three volumes).
  // (A direction the cone drew is in it: tested again, a small far light's would fall out to rounding.)
  float density = outside ? (!by_box || dot(dir, w) >= cos_max ? 1.0 / (2 * kPi * (1 - cos_max)) : 0.0) : cos_n / kPi;
  if (box_too) {
    float b_in, b_out;
    GlowBoxSpan(middle - half, middle + half, dir, b_in, b_out);
    const float by_volume = b_out > b_in ? (b_out - b_in) * (b_out * b_out + b_out * b_in + b_in * b_in) /
                                               (24 * half.x * half.y * half.z)
                                         : 0.0;  // (the cubes' difference factored: far from a thin box)
    density = 0.5 * (density + by_volume);
  }
  if (!(density > 0)) return false;
  glow = asfloat(LampsIn.Load3(light_at0 + 16)) * (cos_n / (density * chance * kPi));
  return true;
}

// The glow lights' irradiance at `hit` over pi from a sample traced on the spot (the characters' pass and the bounce
// cache's update; the base pass's pixels take theirs in PathGlow, path_indirect.hlsl): GlowSample's, where the
// nearest hit from `origin` in its light's box is that light's surface, against the instances `mask` selects and the
// characters and props (environment_instances: light_constants.hlsli's, the TLAS's first prop).
float3 GlowsOverPi(float3 hit, float3 n, float3 origin, uint mask, float3 pre, bool box_too, inout uint state) {
  uint light;
  float3 dir, glow;
  float t_in, t_out;
  if (!GlowSample(hit, n, origin, pre, box_too, state, light, dir, t_in, t_out, glow)) return 0;
  return GlowMeets(FF7RT_GLOW_LIGHTS_AT + light * 64, origin, dir, t_in, t_out, mask) ? glow : 0;
}

#endif
