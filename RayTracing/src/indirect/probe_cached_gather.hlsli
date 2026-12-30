// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

#if PATH_INDIRECT_BASE || PATH_INDIRECT_CHAR || GATHER_CACHED
// Cached lighting at static hits, with optional far-field lookup and metallic continuation.
// `through_hair`: a body's rays (surface_rays.hlsli's BodyPixel), of which each card of hair on their way lets its share
// go on, as it does of a light (hair_light.hlsli): the light round the head reaches into its hair and the skin under it.
// `leave_far`: nothing is added for a ray that gets to its reach (g_first_open: far_light.hlsli).
// `own_hair`: the cards nearer than this many cm let it on whole (a hair's own: far_light.hlsli's kOwnHair).
float3 GatherRaySharcFast(float3 origin, float3 direction, float3 sky, inout uint state, out float first_t,
                          uint first_mask, bool first_sky, float emissive_cap, bool allow_metal_bounce,
                          float first_reach = 0.0, float dynamic_reach = 0.0, bool through_hair = false,
                          bool leave_far = false, float own_hair = 0.0) {
  const float hair_lets = through_hair ? float((probe_flags >> kHairLetsShift) & 0xFFu) * (1.0 / 255.0) : 0.0;
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  g_first_dynamic = false;
  g_first_face = 0;
#if FAR_LIGHT
  g_first_open = false;
#endif
  float reach = first_reach;
  uint max_hops = 1;
  bool by_rays = false;         // a hit lit by rays of its own (below): once a path
  uint later_mask = kStatic;    // what the rays after the first meet
  float3 grey = 0, before = 0;  // that hit's colour where none is learned yet, and the light found up to it
  const float on = g_day_shown;  // how strong the day's part is shown
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
#if NO_REACH
    ray.TMax = max_distance;
#else
    // The probes only see static geometry. Keep the same lookup distance, but look for a closer
    // moving surface even beyond it. One closest-hit query keeps a wall in front of a character opaque.
    ray.TMax = reach > 0.0 ? min(max(reach, dynamic_reach), max_distance) : max_distance;
#endif
    RayQuery<RAY_FLAG_NONE> query;
    // (The bounce of a moving hit takes leaves, hair and torn cloth as solid: it passes them all over a character, and
    // asking each costs a tenth of the pass. Under the trees of a promenade 0.3% of a face's bounced light, in a cabin
    // none: docs/recon.md, "Cut-out clothes are mostly whole".)
    query.TraceRayInline(Scene, h != 0 && g_first_dynamic ? RAY_FLAG_FORCE_OPAQUE | kAsDrawn : kAsDrawn,
                         h == 0 ? first_mask : later_mask, ray);
    float masked_t = -1, strand_t = -1;
    while (query.Proceed()) {
      bool cloth = false;
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics(), cloth)) {
        if (hair_lets > 0 && h == 0 && StrandsAt(query.CandidateInstanceContributionToHitGroupIndex(), cloth) &&
            (query.CandidateTriangleRayT() < own_hair || Random(state) < hair_lets))
          continue;
        masked_t = query.CandidateTriangleRayT();
        strand_t = cloth ? -1 : masked_t;
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (ThroughCrack(ray, h == 0 ? first_mask : later_mask,
                     query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : 1e30))
      break;
#if !NO_REACH
    bool use_far = query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
    if (!use_far && reach > 0.0)
      use_far = query.CommittedRayT() > reach && query.CommittedInstanceIndex() < environment_instances;
    if (use_far && reach > 0.0 && reach < max_distance) {
#if FAR_LIGHT
      if (leave_far) {
        g_first_open = true;
        break;
      }
#endif
      float3 far;
      if (FarFieldAt(origin, direction, reach, far)) {
        const float day = g_day;
        radiance += weight * far * DayKeeps(day, on);
        break;
      }
      reach = 0.0;
      h -= 1u;
      continue;
    }
#endif
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (h > 0 || first_sky)) radiance += weight * SkyShare(direction) * sky * DayKeeps(1, on);
      break;
    }
    const float t = query.CommittedRayT();
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    if (h == 0) {
      first_t = t;
      g_first_dynamic = !env_hit;
      g_first_face = env_hit && t != masked_t ? (query.CommittedTriangleFrontFace() ? 1u : 2u) : 0u;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && env_hit) break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float3 normal = HitNormal(query, ray.Direction);
    float3 hit_base;
    float hit_metal;
    bool learned;
    const float3 albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                          query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                                          hit_base, hit_metal, learned);
    if (!env_hit && h == 0) {
      g_first_learned = learned;
      g_first_material = albedo;
    }
    float3 irr = 0, em = 0;
    const bool bounces = (probe_flags & kOneBounce) == 0;
    bool lit = false, own_rays = false;  // irr is the light at the hit; or the hit takes rays of its own to find it
    if (env_hit) {
      lit = BounceCacheOn() && BounceLight(hit, normal, state, irr, em, !by_rays);
      own_rays = !lit && !by_rays && bounces && BounceCacheOn() && (bounce_flags & kBounceMissCascades) == 0 &&
                 !(allow_metal_bounce && h == 0 && hit_metal > 0.20);
    } else if (h == 0) {
#if MOVING_CELLS
      lit = bounces && MovingLight(query, hit, normal, t == strand_t, length(hit - camera), state, irr);
#endif
      own_rays = bounces && !lit;
      if (emissive_cap > 0.0) em = HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex());
#if MOVING_CELLS
    } else {
      // The walls that a hit without a cell's light sees pay for themselves too. With no sun of their own there a cabin
      // by day was 12% too dark in a cut's first two frames, with one of them 7%. (kMovingOff: tests.)
      own_rays = bounces && h < ((bounce_flags & kMovingOff) != 0 ? kMovingBounces : kMovingFirst);
#endif
    }
    const float cells_day = g_day;  // (what the cell's light has of the day)
    if (own_rays) {
      // Two kinds of hit are lit as the cache's update lights a cell (probes.hlsl, BounceUpdate): the sun and the lamps
      // at it now, its bounce by one more hop of this loop, a cosine ray.
      // One with no cell's light (one claimed this frame: a place first seen; one ray in 10,000 once the cache has the
      // view). The next hit gives its cell's light, read and never claimed (the cascades' where it has none). The
      // cascades in its place were no cell's light: a dark cell's twice and more, a lit one's a third (they leave its
      // direct light out), and Ray Reconstruction kept the frame a view first took them in its history (docs/plan.md,
      // "Fresh history"). In this loop, not a gather of its own: GatherRayAt's call doubled the pass's code.
      // And a character, a prop or the set of a ride whose cell has no light yet (moving_cells.hlsli). The cascades know
      // nothing of what moves: inside a flying cabin they hold the daylight outside it, on every wall.
      by_rays = true;
      const uint mask = env_hit ? kStatic : first_mask;
      const float3 diffuse = albedo + hit_base * (hit_metal * 0.65);
      const float bias = HitLift(hit, camera, !env_hit && t != strand_t);
      const float3 at = env_hit ? WallSafeOrigin(hit, normal, bias) : hit + normal * bias;
      float3 direct = SunToward(normal);
      if (any(direct > 0) && !SunSeen(at, normal, 0.0, mask)) direct = 0;
      const float3 of_day = direct;
      // (At the hit, their shadow rays from the lifted origin, as the update's: probes.hlsl, BounceUpdate.)
      direct += LampsOverPiStochastic(hit, normal, dot(at - hit, normal), mask, pre, state);
      if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      if (!env_hit && !learned && h == 0) {
        grey = max(diffuse, 1e-3);
        before = radiance;
      }
      radiance += weight * diffuse * direct * DayKeeps(DayOf(diffuse * direct, diffuse * of_day), on);
      weight *= diffuse;
      float3 tb, bb;
      Basis(normal, tb, bb);
      const float u = Random(state), v = 2 * kPi * Random(state);
      direction = normalize(sqrt(u) * cos(v) * tb + sqrt(u) * sin(v) * bb + sqrt(max(0.0, 1 - u)) * normal);
      origin = at;
      reach = 0.0;
      later_mask = mask;
      max_hops = h + 2u;
      continue;
    }
    if (!lit && bounces) ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr);
    irr *= DayKeeps(lit ? cells_day : any(irr > 0) ? g_day : 0.0, on);
    if (!env_hit) {
      if (h > 0) irr *= HemmedIn();
      if (h == 0 && !learned) g_first_material = irr;
    }
    if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
    if (allow_metal_bounce && h == 0 && env_hit && hit_metal > 0.20) {
      radiance += weight * albedo * irr;
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        const float bias = HitLift(hit, camera, false);
        weight *= hit_base * hit_metal;
        origin = hit + normal * bias;
        direction = r2;
        reach = 0.0;
        max_hops = 2;
        continue;
      }
    }
    // Preserve warm/colored bounce energy off metallic surfaces on diffuse & 2nd-hop hits instead of crushing to black.
    radiance += weight * (albedo + hit_base * (hit_metal * 0.65)) * irr;
    break;
  }
  if (any(grey > 0)) g_first_material = max(0, radiance - before) / grey;
  return all(isfinite(radiance)) ? radiance : 0;
}
#endif
