// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

#if PATH_INDIRECT_SPEC || SHARED_GLOSSY
// The field is baked from static rays. At a moving hit, sample one cosine direction to see
// whether the field reaches it. If another moving surface intervenes, use the light that
// surface reflects instead. A closer static wall is already in the field and takes priority.
// Keep this draw independent of the random sequence used for the next sample.
float3 MovingBounce(float3 hit, float3 normal, float bias, float3 pre, uint mask, uint state, float3 open_light) {
  float3 tangent, bitangent;
  Basis(normal, tangent, bitangent);
  const float u = Random(state), phi = 2.0 * kPi * Random(state);
  RayDesc ray;
  ray.Origin = hit + normal * bias;
  ray.Direction = sqrt(u) * (cos(phi) * tangent + sin(phi) * bitangent) + sqrt(1.0 - u) * normal;
  ray.TMin = 0;
  ray.TMax = min(max_distance, kMovingReach);
  RayQuery<RAY_FLAG_NONE> q;
  TraceScene(q, ray, mask);
  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT && q.CommittedInstanceIndex() >= environment_instances) {
    const float3 p = ray.Origin + ray.Direction * q.CommittedRayT();
    const float3 n = HitNormal(q, ray.Direction);
    const float3 albedo = HitAlbedoFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                       q.CommittedTriangleBarycentrics());
    float3 irradiance;
    ProbesIrradianceFast(p - pre, n, -ray.Direction, state, irradiance);
    return albedo * irradiance * HemmedIn();
  }
  return open_light;
}

// The bounced light at a reflection's hit on the environment, by one cosine ray from it: what a surface within
// kHitBounceReach gives on, by the cache's light there, else what arrives from the ray's direction at its end, by the
// cascades. The cascades' light at the hit itself is the light in the open air in front of it: 1.2 to 1.8 times what
// reaches a wall between others, and a sharp reflection showed each of them so (`probes_test --pt-reference`).
// The ray only reads the cache. Its own random numbers, as MovingBounce's. g_day: of the light given.
static const float kHitBounceReach = 100.0;  // cm
float3 HitBounce(float3 hit, float3 normal, float bias, float3 pre, uint state) {
  float3 tangent, bitangent;
  Basis(normal, tangent, bitangent);
  const float u = Random(state), phi = 2.0 * kPi * Random(state);
  RayDesc ray;
  ray.Origin = WallSafeOrigin(hit, normal, bias);
  ray.Direction = normalize(sqrt(u) * cos(phi) * tangent + sqrt(u) * sin(phi) * bitangent +
                            sqrt(max(0.0, 1.0 - u)) * normal);
  ray.TMin = 0;
  ray.TMax = min(max_distance, kHitBounceReach);
  RayQuery<RAY_FLAG_NONE> q;
  TraceScene(q, ray, kStatic);
  float3 light;
  if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    if (!FarFieldAt(ray.Origin, ray.Direction, ray.TMax, light))
      ProbesIrradianceFast(hit - pre, normal, normal, state, light);
    return light;
  }
  const float3 p = ray.Origin + ray.Direction * q.CommittedRayT();
  const float3 n = HitNormal(q, ray.Direction);
  float3 emissive;
  if (!BounceCacheOn() || !BounceLight(p, n, state, light, emissive, false))
    ProbesIrradianceFast(p - pre, n, -ray.Direction, state, light);
  return light * HitAlbedoFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                               q.CommittedTriangleBarycentrics());
}

// Glossy reflections. Keep the static field on the environment and the metallic continuation.
float3 GatherRayDirectSpec(float3 origin, float3 direction, float3 sky, inout uint state, out float first_t,
                           uint first_mask, bool first_sky, float emissive_cap, bool static_only) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  uint max_hops = 1;
  // Tests (the add-on's pt_debug, addon_state.hpp): 4 a hit is a diffuse surface alone, as the tests' references'
  // hits are (no reflection off a metal on from it, none of a metal's colour in what it gives back); 64 no bounced
  // light at the first hit; 32 the cascades' there, as it was before 2026-12-29 (HitBounce).
#if PATH_INDIRECT_SPEC
  const bool lambert_hits = (samples_pitch & 4u) != 0;
  const bool omit_bounce = (samples_pitch & 64u) != 0;
  const bool open_bounce = (samples_pitch & 32u) != 0;
#else
  const bool lambert_hits = false, omit_bounce = false, open_bounce = false;
#endif
  const float on = g_day_shown;  // how strong the day's part is shown
  g_first_face = 0;
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(Scene, kAsDrawn, h == 0 ? first_mask : kStatic, ray);
    float masked_t = -1;
    while (query.Proceed()) {
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
        masked_t = query.CandidateTriangleRayT();
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (ThroughCrack(ray, h == 0 ? first_mask : kStatic,
                     query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : 1e30))
      break;
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (h > 0 || first_sky)) radiance += weight * SkyShare(direction) * sky * DayKeeps(1, on);
      break;
    }
    const float t = query.CommittedRayT();
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    if (h == 0) {
      first_t = t;
      g_first_face = env_hit && t != masked_t ? (query.CommittedTriangleFrontFace() ? 1u : 2u) : 0u;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && env_hit) break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float bias = HitLift(hit, camera, !env_hit && t != masked_t);
    const float3 normal = HitNormal(query, ray.Direction);
    float3 hit_base;
    float hit_metal;
    const float3 albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                          query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                                          hit_base, hit_metal);
    // 2nd hop (metallic reflection continuation): fast SHaRC / DDGI lookup avoids doubling shadow rays.
    if (h > 0) {
      float3 irr = 0, em = 0;
      if (env_hit && BounceCacheOn()) {
        if (!BounceLight(hit, normal, state, irr, em) && (probe_flags & kOneBounce) == 0)
          ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr);
      } else if ((probe_flags & kOneBounce) == 0) {
        ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr);
      }
      const float3 given = (albedo + hit_base * (hit_metal * 0.65)) * irr;
      radiance += weight * given * DayKeeps(any(irr > 0) ? g_day : 0.0, on);
      if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      break;
    }
    // 1st hop: spatially independent direct sun + RIS-16 lamps + rock-steady DDGI bounce (zero SHaRC pulsing!).
    const bool moving = !env_hit && !static_only && (first_mask & kDynamic) != 0;
    const uint shadow_mask = moving ? first_mask : kStatic;
    float3 sun = SunToward(normal);
    if (any(sun > 0) && !SunSeen(hit, normal, bias, shadow_mask)) sun = 0;
    const float3 lamps = LampsOverPiStochastic(hit, normal, bias, shadow_mask, pre, state);
    // (Their light: the cascades' on a thing that moves, HitBounce's on the environment. The cache's own at the hit has
    // the right amount too, but it moves as its samples come in, and a reflection shows that as pulsing: 620e1dc.)
    float3 bounced = 0;
    float bounced_day = 0;
    if ((probe_flags & kOneBounce) == 0 && !omit_bounce) {
      g_day = 0;
      if (env_hit && !open_bounce)
        bounced = HitBounce(hit, normal, bias, pre, Hash(state ^ 0x19B53A91u));
      else
        ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, bounced);
      bounced_day = g_day;
      if (moving) bounced = MovingBounce(hit, normal, bias, pre, first_mask, Hash(state ^ 0x19B53A91u), bounced);
    }
    const float3 bounce_alb = env_hit || lambert_hits ? albedo : (albedo + hit_base * (hit_metal * 0.65));
    bounced = SeenLight(bounced, !env_hit, bounced_day);
    const float3 given = bounce_alb * (sun + lamps + bounced);
    const float through = DayKeeps(DayOf(given, bounce_alb * (sun + bounced * bounced_day)), on);
    radiance += weight * bounce_alb * (sun + lamps + bounced * SeenLift()) * through;
    if (emissive_cap > 0.0) {
      if (!env_hit) {
        radiance += weight * ClampEmissive(HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex()),
                                           emissive_cap);
      } else if (BounceCacheOn()) {
        const float3 em = BounceEmissiveReadOnly(hit, normal, state);
        if (any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      }
    }
    if (env_hit && hit_metal > 0.20 && !lambert_hits) {
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        weight *= hit_base * hit_metal;
        origin = hit + normal * bias;
        direction = r2;
        max_hops = 2;
        continue;
      }
    }
    break;
  }
  return all(isfinite(radiance)) ? radiance : 0;
}
#endif

// `first_reach` above 0 (the RR form's characters, docs/plan.md, stage 6, "The characters' far field"): the first ray
// traced that far only; past it, nothing met, the light from the cascades at its end with the ray's direction as the
// normal (what arrives from round that direction, averaged over their many rays: no rare bright ray), or, where no
// cascade holds that point, the ray traced on.
// `g_gathered_free`: how much of what it gives is not the day's (nits; the bounce cache's update keeps it).
static float g_gathered_free = 0;
float3 GatherRayAt(float3 origin, float start, float3 direction, uint hits, float3 sky, inout uint state,
                   out float first_t, out float3 first_normal, uint first_mask = kStatic, bool first_sky = true,
                   float first_reach = 0, uint diag_skip = 0, bool exact_far = false, float emissive_cap = 0,
                   bool use_bounce_cache = true, bool allow_metal_bounce = false) {
#if GATHER_TAG
  g_tag_kind = 0;
  g_tag_hop = 0;
  g_tag_value = 0;
  g_tag_d = 0;
#endif
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  first_normal = -direction;
  g_first_dynamic = false;
  float reach = first_reach;
  uint max_hops = hits;
  const float on = g_day_shown;  // how strong the day's part is shown
  g_gathered_free = 0;
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = start;
#if NO_REACH
    ray.TMax = max_distance;
#else
    ray.TMax = reach > 0 ? min(reach, max_distance) : max_distance;
#endif
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(Scene, kAsDrawn, h == 0 ? first_mask : kStatic, ray);
    float masked_t = -1;
    while (query.Proceed()) {
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
        masked_t = query.CandidateTriangleRayT();
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (ThroughCrack(ray, h == 0 ? first_mask : kStatic,
                     query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? query.CommittedRayT() : 1e30))
      break;
#if !NO_REACH
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && reach > 0 && reach < max_distance) {
      if ((diag_skip & 8u) != 0) break;
      float3 far;
      // Exact 8-probe sqrt-blended Chebyshev far-field on characters & detail (PixelLightExtra + ReflectRrChar):
      // eliminates 1-probe stochastic spikes beside bright wall-lantern / window probes (11x less skin flare light,
      // 10x less character flare light) while environment passes (NO_REACH=1) keep the fast 1-probe stochastic path.
      if (h == 0 && g_far_elsewhere) break;
      const bool ok_far = FarFieldAt(origin, direction, reach, far);
      if (ok_far) {
        const float day = g_day;
        radiance += weight * far * DayKeeps(day, on);
        g_gathered_free += Luminance(weight * far) * (1 - day);
        break;
      }
      reach = 0;  // no cascade there: retrace this hop to full max_distance
      h -= 1u;    // (the loop's ++h retries the same hop h)
      continue;
    }
#endif
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (diag_skip & 4u) == 0 && (h > 0 || first_sky))
        radiance += weight * SkyShare(direction) * sky * DayKeeps(1, on);
#if GATHER_TAG
      if (sky_on != 0 && (diag_skip & 4u) == 0 && (h > 0 || first_sky)) TagTerm(2, h, weight * SkyShare(direction) * sky, 0);
#endif
      break;
    }
    const float t = query.CommittedRayT();
    if (h == 0) {
      first_t = t;
      g_first_dynamic = query.CommittedInstanceIndex() >= environment_instances;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && query.CommittedInstanceIndex() < environment_instances)
      break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float bias = normal_bias + normal_scale * length(hit - camera);
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    // Full-Irradiance SHaRC (NVIDIA SHaRC / RTXGI 2.0): on environment hits when SHaRC is enabled, read converged
    // incoming irradiance `(sun + lamps + multi-bounce) / pi` in one 8 B hash lookup and multiply by the hit
    // triangle's crisp albedo — eliminating secondary sun shadow rays, lamp scans, and lamp shadow rays across
    // the ENTIRE 32-lane warp (zero SIMT fallback divergence: rare cold misses claim the cell and use DDGI for 1 frame).
    float3 normal, albedo;
    float3 hit_base = kNeutralAlbedo;
    float hit_metal = 0.0;
    bool traced_on = false;  // (the update's first hop) no cell's light at the hit: lit below, one hop more
#if BOUNCE_CACHE
    if ((use_bounce_cache || h > 0) && BounceCacheOn() && env_hit && diag_skip == 0) {
      normal = HitNormal(query, ray.Direction);
      albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                               query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), hit_base,
                               hit_metal);
      float3 cached_irr = 0, cached_em = 0;
      const bool cached = BounceLight(hit, normal, state, cached_irr, cached_em);
#if BOUNCE_UPDATE
      // The update's ray meets no cell with light: the hit lit as a traced path lights it (its sun and lamps, below)
      // and one hop on, the cache read there, as SHaRC's paths go on past a cell not yet learnt. The cascades in its
      // place are no cell's light (docs/plan.md, "Fresh history": a dark cell's twice and more, a lit one's a third, its
      // direct light theirs to leave out), and a new cell kept them in its mean a second.
      traced_on = !cached && h == 0 && (bounce_flags & (kBounceMissCascades | kBounceUpdateMissCascades)) == 0;
#endif
      if (!traced_on) {
        if (!cached) {
          // Cold cell (claimed above for next frame's BounceUpdate): fall back to DDGI irradiance instead of
          // launching secondary shadow rays so 100% of environment SHaRC warps stay warp-coherent on the 1-ray fast
          // path.
          if ((probe_flags & kOneBounce) == 0)
            ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, cached_irr, false, t);
        }
        const float3 given = (allow_metal_bounce ? albedo : (albedo + hit_base * (hit_metal * 0.65))) * cached_irr;
        const float day = any(given > 0) ? g_day : 0.0;
        radiance += weight * given * DayKeeps(day, on);
        g_gathered_free += Luminance(weight * given) * (1 - day);
        if (emissive_cap > 0.0 && any(cached_em > 0.0)) {
          const float3 glow = weight * ClampEmissive(cached_em, emissive_cap);
          radiance += glow;
          g_gathered_free += Luminance(glow);
        }
        if (h == 0) first_normal = normal;
        // Phase 3: 2nd-bounce specular continuation when a reflection ray hits a metallic environment surface (brass
        // railings, chrome trim, mirrors, steel hulls) so reflected metals gleam instead of turning pitch black.
        if (allow_metal_bounce && h == 0 && hit_metal > 0.20) {
          const float3 r2 = reflect(ray.Direction, normal);
          if (dot(r2, normal) > 0.0) {
            weight *= hit_base * hit_metal;
            origin = hit + normal * bias;
            direction = r2;
            start = 0;
            reach = 0;
            max_hops = max(max_hops, 2u);
            continue;
          }
        }
        break;
      }
      max_hops = max(max_hops, h + 2u);
    }
#endif
    // A first hop's hit on a character or prop (the contact's, builds 48-49; the reflections' of characters) has its
    // sun and lamps shadowed by what that hop meets too: a body shades itself (the inside of an arm, under a hat's
    // brim), where the environment alone lit every face of it turned to the sun (build 49). The sun's by the
    // environment as before and the characters and props within kNearShadow apart (the whole ray against them cost
    // 0.35 ms on 8760).
    const uint shadow_mask = h == 0 && !env_hit ? first_mask : kStatic;
    normal = HitNormal(query, ray.Direction);
    albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                             query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), hit_base,
                             hit_metal);
    float3 shading = normal;
#if WATER_MATERIAL
    if (h == 0 && env_hit && g_water_material && (query.CommittedInstanceID() & kAlphaNoRecord) == 0) {
      const uint mesh = query.CommittedInstanceID() + query.CommittedGeometryIndex();
      if (mesh < alpha_records && mesh >= query.CommittedInstanceID()) {
        const uint2 address = WaterKey(hit - pre, g_water_legacy ? mesh + 1u : 0u);
        const uint4 record = WorkBuf.Load4(address.x);
        g_water_support = ApplyWaterMaterial(record, address.y, samples_pitch, WaterLocal(hit - pre),
                                             g_water_legacy, normal, albedo, shading);
      }
    }
#endif
    float3 sun = (diag_skip & 1u) == 0 ? SunToward(shading) : 0;
    if (any(sun > 0) && !SunSeen(hit, normal, bias, kStatic)) sun = 0;
    if (shadow_mask != kStatic && any(sun > 0) && !SunSeenWithin(hit, normal, bias, shadow_mask & ~kStatic, kNearShadow))
      sun = 0;
#if GATHER_TAG
    bool marked = false;
    const float3 lamps = (diag_skip & 2u) != 0 ? 0 : LampsOverPi(hit, normal, bias, shadow_mask, pre, marked);
#else
#if BOUNCE_CACHE
    const bool hop_lamps = !traced_on || (bounce_flags & kBounceHopNoLamps) == 0;
#else
    const bool hop_lamps = true;
#endif
    const float3 lamps =
        (diag_skip & 2u) != 0 || !hop_lamps ? 0 : LampsOverPiStochastic(hit, normal, bias, shadow_mask, pre, state);
#endif
    const float3 lit = albedo * (sun + lamps);
    radiance += weight * lit * DayKeeps(DayOf(lit, albedo * sun), on);
    g_gathered_free += Luminance(weight * albedo * lamps);
    if (h == 0 && emissive_cap > 0 && !env_hit) {
      radiance += weight * ClampEmissive(HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex()),
                                         emissive_cap);
    }
#if BOUNCE_CACHE || BOUNCE_EMISSIVE_READ
    if (h == 0 && emissive_cap > 0 && env_hit && BounceCacheOn()) {
      const float3 em = BounceEmissiveReadOnly(hit, normal, state);
      if (any(em > 0.0)) {
        const float3 glow = weight * ClampEmissive(em, emissive_cap);
        radiance += glow;
        g_gathered_free += Luminance(glow);
      }
    }
#endif
#if GATHER_TAG
    TagTerm(0, h, weight * albedo * sun, 0);
    TagTerm(1, h, weight * albedo * lamps, g_tag_lamp_d);
#endif
    if (h == 0) first_normal = normal;
    if (allow_metal_bounce && h == 0 && env_hit && hit_metal > 0.20) {
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0 && any(albedo > 0.0)) {
          float3 b_diff = 0;
          if (ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, b_diff, false, t)) {
            float day = g_day;
            const float3 seen = albedo * SeenLight(b_diff, false, day);
            radiance += weight * seen * (SeenLift() * DayKeeps(day, on));
            g_gathered_free += Luminance(weight * seen) * (1 - day);
          }
        }
        weight *= hit_base * hit_metal;
        origin = hit + normal * bias;
        direction = r2;
        start = 0;
        reach = 0;
        max_hops = max(max_hops, 2u);
        continue;
      }
    }
    weight *= albedo;
    if (h + 1 == max_hops || (h == 0 && g_dynamic_ends && !env_hit)) {
      float3 bounced = 0;
      g_day = 0;
      // The finest cascade that holds the hit alone, no fade into the next (2026-11-23, docs/plan.md "Trace's parts"):
      // as near the reference or nearer (the market's covered places 1.027x against 1.032x with two traced hits,
      // 1.078x against 1.100x with one), 0.03-0.04 ms a pass cheaper, its seam a frame below the cascades' own steps.
#if GATHER_TAG
      if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0)
        ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, false);
#else
      if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0) {
#if !NO_REACH
        if (first_reach > 0)
          ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, false, false, t);
        else
#endif
          ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, bounced, false, t);
      }
#endif
      float day = g_day;
      bounced = SeenLight(bounced, !env_hit, day);
      radiance += weight * bounced * (SeenLift() * DayKeeps(day, on));
      g_gathered_free += Luminance(weight * bounced) * (1 - day);
#if GATHER_TAG
      TagTerm(3, h, weight * bounced, 0);
#endif
      break;
    }
    const float u = Random(state), v = 2 * kPi * Random(state);
    float3 tb, bb;
    Basis(normal, tb, bb);
    direction = normalize(sqrt(u) * cos(v) * tb + sqrt(u) * sin(v) * bb + sqrt(max(0.0, 1 - u)) * normal);
    origin = hit + normal * bias;
    start = 0;
  }
  return all(isfinite(radiance)) ? radiance : 0;
}

float3 GatherRay(float3 origin, float start, float3 direction, uint hits, float3 sky, inout uint state,
                 float first_reach = 0) {
  float first_t;
  float3 first_normal;
  return GatherRayAt(origin, start, direction, hits, sky, state, first_t, first_normal, kStatic, true, first_reach);
}
