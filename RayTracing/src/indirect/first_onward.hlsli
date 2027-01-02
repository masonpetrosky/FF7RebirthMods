// SPDX-License-Identifier: MIT
// In the first frame we have no snapshot of any moving surface in this shot.
// Use the same bounce limit as the pixel path on a miss. Stopping at the first wall loses much
// of the light reaching the faces inside the cabin through its windows.
float3 MovingOnward(float3 origin, float3 direction, float3 pre, inout uint state, out float free) {
  float3 light = 0, weight = 1;
  free = 0;
  const uint mask = kStatic | kDynamic;
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  [loop] for (uint h = 1; h <= kMovingFirst; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
    q.TraceRayInline(Scene, kAsDrawn, mask, ray);
    q.Proceed();
    if (ThroughCrack(ray, mask, q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 1e30))
      break;
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0) light += weight * SkyShare(ray) * BounceSky() * DayKeeps(1, 1);
      break;
    }
    const bool env_hit = q.CommittedInstanceIndex() < environment_instances;
    if (env_hit && !q.CommittedTriangleFrontFace()) break;
    const float3 hit = origin + direction * q.CommittedRayT(), normal = HitNormal(q, direction);
    float3 base;
    float metal;
    const float3 albedo = HitMaterialFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                          q.CommittedTriangleBarycentrics(), base, metal);
    const float3 diffuse = albedo + base * (metal * 0.65);
    if (env_hit || h == kMovingFirst) {
      float3 irr = 0, glow = 0;
      g_day = 0;
      if (!env_hit || !BounceCacheOn() || !BounceLight(hit, normal, state, irr, glow, false)) {
        if (!ProbesIrradianceFast(hit - pre, normal, -direction, state, irr)) g_day = 0;
        if (!env_hit) irr *= HemmedIn();
      }
      const float day = g_day;
      const float3 lit = weight * diffuse * irr;
      const float3 emission = weight * ClampEmissive(glow, kMovingGlow);
      free += Luminance(lit) * (1 - day) + Luminance(emission);
      light += lit * DayKeeps(day, 1) + emission;
      break;
    }
    const float lift = HitLift(hit, camera, true);
    origin = hit + normal * lift;
    float3 sun = SunToward(normal);
    if (any(sun > 0) && !SunSeen(origin, normal, 0.0, mask)) sun = 0;
    const float3 lamps = LampsOverPiStochastic(hit, normal, lift, mask, pre, state);
    weight *= diffuse;
    free += Luminance(weight * lamps);
    light += weight * (sun + lamps) * DayKeeps(DayOf(diffuse * (sun + lamps), diffuse * sun), 1);
    float3 t, b;
    Basis(normal, t, b);
    const float u = Random(state), v = 2 * kPi * Random(state);
    direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal);
  }
  return light;
}
