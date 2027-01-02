// SPDX-License-Identifier: MIT
// Included by probes.hlsl for MOVING_UPDATE.

// Light the cells on moving surfaces for the next frame. In a moving set the first cells at a cut can
// also serve the current frame, before PathIndirectChar traces the rest of its paths.
static const float kMovingGlow = 8;  // nits: the most of what glows on the environment that a ray takes from it

#if PRIME_CELLS
#include "indirect/prime_moving.hlsli"
#include "indirect/first_onward.hlsli"
#else
// What a ray from such a cell brings back: the light that the bounce cache has on the environment and these cells on what
// moves, else the probes' (on a moving thing HemmedIn() of it), or the sky. `free`: how much of it is not the day's
// (nits).
float3 MovingOnward(float3 origin, float3 direction, float3 pre, inout uint state, out float free) {
  free = 0;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0;
  ray.TMax = max_distance;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
  q.TraceRayInline(Scene, kAsDrawn, kStatic | kDynamic, ray);
  q.Proceed();
  if (ThroughCrack(ray, kStatic | kDynamic, q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 1e30))
    return 0;
  if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    const float3 sky = BounceSky();
    return sky_on != 0 ? SkyShare(ray) * sky * DayKeeps(1, 1) : 0;
  }
  const bool env_hit = q.CommittedInstanceIndex() < environment_instances;
  if (env_hit && !q.CommittedTriangleFrontFace()) return 0;
  const float t = q.CommittedRayT();
  const float3 hit = origin + direction * t, normal = HitNormal(q, direction);
  float3 base;
  float metal;
  const float3 albedo = HitMaterialFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                        q.CommittedTriangleBarycentrics(), base, metal);
  const float away = length(hit - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  float3 light = 0, glow = 0;
  float kept_free = 0;
  g_day = 0;
  if (!env_hit && MovingKept(q, normal, away, state, light, kept_free)) {
    g_day = 1 - kept_free;
  } else if (!env_hit || !BounceCacheOn() || !BounceLight(hit, normal, state, light, glow, false)) {
    if (!ProbesIrradianceFast(hit - pre, normal, -direction, state, light)) g_day = 0;
    if (!env_hit) light *= HemmedIn();
  }
  const float day = g_day;
  light *= albedo + base * (metal * 0.65);
  glow = ClampEmissive(glow, kMovingGlow);
  free = Luminance(light) * (1 - day) + Luminance(glow);
  return light * DayKeeps(day, 1) + glow;
}
#endif

[numthreads(64, 1, 1)] void MovingUpdate(uint id : SV_DispatchThreadID) {
#if PRIME_CELLS
  if (!PrimeMoving()) return;
  const uint count = min(State.Load(kMovingCountAt), kMovingSlots);
  if (id == 0) State.Store(kMovingPrimedAt, count);
  if (id >= count) return;
#else
  const uint2 listed = State.Load2(kMovingCountAt);
  const uint count = min(listed.x, kMovingSlots);
  if (!ProbesWork() || id >= count || id < listed.y) return;
#endif
  const uint slot = State.Load(kMovingListAt + id * 4);
  const uint key = State.Load(kMovingKeysAt + slot * 4);
  uint wide;
  if (!ResolvePoint(kBounceSlots + slot, kMovingPointsAt + slot * 16, wide)) return;
  float before_free;
  float4 before = BounceUnpack(State.Load2(kMovingSnapshotAt + slot * 8), before_free);
  // Only the selected ray seeds a new cell. The wide cell is always from the prior frame.
  if (!(before.w > 0) && wide < kMovingSlots) {
    before = BounceUnpack(State.Load2(kMovingSnapshotAt + wide * 8), before_free);
    before.w = min(before.w, kMovingPrior);
  }
  const uint parts = (count + kMovingMost - 1) / kMovingMost;
  // MovingKey forces bit zero on. Drop that bit so two or four parts still
  // share the work across every frame.
  if (before.w > kMovingPrior && ((key >> 1) + BounceClock()) % parts != 0) return;
  const uint4 p = State.Load4(kMovingPointsAt + slot * 16);
  const float3 hit = asfloat(p.xyz);  // (translated world: this frame's hit in this frame's scene)
  bool strand;
  const float3 normal = MovingSideOf(p.w, strand);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float lift = HitLift(hit, ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz, !strand);
  const float3 at = hit + normal * lift;
  const uint mask = kStatic | kDynamic;
  uint state = Hash(key * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0x3D4Du));
  float3 t, b;
  Basis(normal, t, b);
  float3 sun = SunToward(normal);
  if (any(sun > 0) && !SunSeen(at, normal, 0.0, mask)) sun = 0;
  float3 rest = 0;
  float free = 0;  // what is not the day's
  [loop] for (uint i = 0; i < kMovingRays; ++i) {
    const float3 lights = LampsOverPiStochastic(hit, normal, lift, mask, pre, state);
    const float u = (i + Random(state)) / kMovingRays, v = 2 * kPi * Random(state);
    float onward_free;
    const float3 onward =
        MovingOnward(at, normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal), pre,
                     state, onward_free);
    rest += lights + onward;
    free += Luminance(lights) + onward_free;
  }
  const float3 estimate = sun + rest / kMovingRays;
  free /= kMovingRays;
  const float n = min(max(before.w, 0) + kMovingRays, kMovingSamples), share = kMovingRays / n;
  const float3 light = clamp(lerp(before.rgb, estimate, share), 0, 60000);
  free = lerp(before_free * Luminance(before.rgb), free, share) / max(Luminance(light), 1e-9);
  HealthCount(kHealthMoving, true);
  if (all(isfinite(light)) && isfinite(free))
    State.Store2(kMovingLightAt + slot * 8, BouncePack(float4(light, n), saturate(free), Random(state)));
}
