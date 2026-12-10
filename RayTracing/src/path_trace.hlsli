// The path tracer's core (docs/plan.md, stage 6, "The path tracer's first piece"; stage 7's path-traced mode builds on
// it), shared by the tests' references (tests/gi_reference.hlsl: Paths, Specular, Furnace):
//   - AddPathLight: the light arriving along a ray, as a path into our environment: the sun through a shadow ray and
//     the lamps (PATH_LAMPS) at each front-face hit, onward cosine-weighted with the hit's albedo, the sky at a miss,
//     ended inside geometry (an opaque back face) or after `max_hits` hits, Russian roulette from the third. Hits are
//     Lambert only: a hit's own specular needs materials stage 4 does not read (roughness, metallic).
//   - The game's surface as its ambient and reflection composite reads its G-buffer (Kalm 14568's DXIL; NPC Motion's
//     rr_guides.hlsl): roughness, metallic, F0; the game's environment BRDF (its fit of GGX's directional albedo E and
//     the Fresnel term, and the multiple-scattering compensation it multiplies in).
//   - GGX: the visible normals sampled (Heitz 2018, "Sampling the GGX Distribution of Visible Normals"), Smith's
//     height-correlated masking-shadowing, Schlick's Fresnel.
// Include after alpha.hlsli, albedo.hlsli, scene_rays.hlsli, surface_rays.hlsli, gi_light.hlsli and (PATH_LAMPS)
// lamps.hlsli; the includer's constants hold light_constants.hlsli's fields and its View cbuffer ViewRows.
// SPDX-License-Identifier: MIT

static const uint kPathMask = 0x02;  // InstanceMask bit of the environment alone (draws.hpp), as the probes'

// A ray into the environment alone, a masked surface's back taken as a front (two-sided foliage, as the probes'):
// whether it hit, and at a front face.
bool TracePath(RayDesc ray, inout RayQuery<RAY_FLAG_NONE> query, out bool front) {
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kPathMask, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  front = false;
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  front = query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t;
  return true;
}

#if PATH_GLOW
// What glows (tests only: probes_test --glow): the characters' and props' emitted radiance as build 37 learns it
// (albedo.hlsli, HitEmissive) where `ray` meets one at its front, or either side of a cut-out surface (as TracePath
// takes the environment's: the game culls a one-sided face's back); the path goes on as if it were not there (their
// own light and shadows stay out of the reference).
float3 PathGlow(RayDesc ray) {
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, 0x04, ray);  // kDynamic (draws.hpp): the characters and props alone
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT ||
      !(query.CommittedTriangleFrontFace() || query.CommittedRayT() == masked_t))
    return 0;
  return HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex());
}
#endif

// The light arriving along the ray from `origin` (translated world; hits nearer than `start` cm the surface itself) in
// `direction`, times `weight`, added into `sum` bounce by bounce (added there, not returned, so the diffuse reference
// sums its paths in the order it always did).
void AddPathLight(float3 origin, float start, float3 direction, float3 weight, uint max_hits, float3 sky_color,
                  inout uint state, inout float3 sum) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  for (uint hits = 0; hits < max_hits; ++hits) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = start;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;
    bool front;
    if (!TracePath(ray, query, front)) {
#if PATH_GLOW
      sum += weight * PathGlow(ray);
#endif
      if (sky_on != 0) sum += weight * SkyShare(direction) * sky_color;
      break;
    }
#if PATH_GLOW
    {
      RayDesc glow_ray = ray;
      glow_ray.TMax = query.CommittedRayT();
      sum += weight * PathGlow(glow_ray);
    }
#endif
    if (!front) break;  // inside geometry: no light
    const float3 hit_point = ray.Origin + ray.Direction * query.CommittedRayT();
    const float bias = normal_bias + normal_scale * length(hit_point - camera);
    float3 n, albedo;
    const float3 sun = HitSunOverPi(query, direction, hit_point, bias, kPathMask, n, albedo);
#if PATH_LAMPS
    bool marked = false;  // the probes' (lamps build 4); a path has no averaging to take it
    const float3 lamps =
        LampsOverPi(hit_point, n, bias, kPathMask, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, marked);
#else
    const float3 lamps = 0;
#endif
    sum += weight * albedo * (sun + lamps);
    weight *= albedo;
    if (hits >= 2) {  // Russian roulette from the third hit
      const float keep = min(max(max(weight.r, weight.g), weight.b), 0.95);
      if (!(Random(state) < keep)) break;
      weight /= keep;
    }
    // On, cosine-weighted off the hit's normal (its weight the albedo, taken above).
    const float u = Random(state), v = 2 * kPi * Random(state);
    float3 t, b;
    Basis(n, t, b);
    direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * n);
    origin = hit_point + n * bias;
    start = 0;
  }
}

// --- The game's surface (its G-buffer as the composite decodes it): game_surface.hlsli ---

#include "game_surface.hlsli"

// --- GGX ---

#include "ggx.hlsli"
