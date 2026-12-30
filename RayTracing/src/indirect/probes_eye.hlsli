// SPDX-License-Identifier: MIT
// Included by probes.hlsl for PROBE_EYE.

// How far the eye has adjusted to the place (day_light.hlsli), one number for the view: rays from the camera all round,
// each with the light there as it would be shown under states of the eye, 1/8 to 8 times. EyeSettle takes the one
// that brings the mean of the stops to where that place looks to an eye that is used to it: a room by day dimmer than
// the open, and lit. All round, and not what is in the picture: a turn of the camera is not another place.
//   It opens by all the light there and closes by the day's alone: a lamp does not dim a window. And it closes only where
// the game's exposure is one for the dark. In the open the sky lies -2 to 3 stops over the picture's white, in rooms and
// caves 5 to 12 (measured in 15 places), and the open needs no help.
static const uint kEyeSteps = 13, kEyeWords = 3 + 2 * kEyeSteps;  // (the opening's, then the closing's)
static const float kEyeStep = 0.25;                       // stops
static const float kEyeLow = -10, kEyeHigh = 2;           // stops from the picture's white: what lies past counts as that
static const float kEyeFine = 1024, kEyeDayMost = 64;

#if EYE_SETTLE

// How bright a place of that mean light looks to an eye that is used to it, over the picture's range (Krawczyk et al.
// 2005, "Perceptual Effects in Real-Time Tone Mapping", from measurements of how photographers and eyes set it).
float EyeKey(float nits) { return 1.03 - 2 / (2 + log(nits + 1) / log(10.0)); }
static const float kEyeDark = 3, kEyeDarkAll = 6;  // stops of the sky over the picture's white: from here on, and wholly
static const float kEyeOpen = 0.18, kEyeDay = 2000;  // the open by day, its mean over the picture's white, and in nits

[numthreads(1, 1, 1)] void EyeSettle() {
  const uint rays_met = State.Load(kEyeSumsAt);
  const float day_open = State.Load(kEyeSumsAt + 4), day_all = State.Load(kEyeSumsAt + 8);
  float sums[kEyeSteps], closed[kEyeSteps];
  uint k;
  [unroll] for (k = 0; k < kEyeSteps; ++k) {
    sums[k] = State.Load(kEyeSumsAt + 12 + k * 4);
    closed[k] = State.Load(kEyeSumsAt + 12 + (kEyeSteps + k) * 4);
  }
  [unroll] for (k = 0; k < kEyeWords; ++k) State.Store(kEyeSumsAt + k * 4, 0u);
  if (!ProbesWork() || rays_met == 0) return;
  [unroll] for (k = 0; k < kEyeSteps; ++k) {
    sums[k] = sums[k] / (kEyeFine * rays_met) + kEyeLow;
    closed[k] = closed[k] / (kEyeFine * rays_met) + kEyeLow;
  }
  const float nits = exp2(sums[0]) / max(pre_exposure, 1e-9);
  const float wants = log2(kEyeOpen * EyeKey(nits) / EyeKey(kEyeDay));
  float steps = 0;
  if (sums[0] < wants) {
    steps = kEyeSteps - 1;
    [loop] for (k = 1; k < kEyeSteps; ++k)
      if (sums[k] >= wants) {
        steps = k - 1 + (wants - sums[k - 1]) / max(sums[k] - sums[k - 1], 1e-6);
        break;
      }
  } else if (closed[0] > wants) {
    steps = kEyeSteps - 1;
    [loop] for (k = 1; k < kEyeSteps; ++k)
      if (closed[k] <= wants) {
        steps = k - 1 + (closed[k - 1] - wants) / max(closed[k - 1] - closed[k], 1e-6);
        break;
      }
    steps *= -smoothstep(kEyeDark, kEyeDarkAll, log2(max(Luminance(BounceSky()) * pre_exposure, 1e-9)));
  }
  // (Someone before the camera is not a cabin: from seven tenths on it counts as the open.)
  const float enclosed = day_open > 0 ? saturate(day_all / (0.7 * day_open)) : 1;
  if (eye_share < 0) steps = log2(-eye_share) / kEyeStep;  // (a test's: as it says)
  const float share = State.Load(kEyeAt + 12) != 0 && eye_share >= 0 ? eye_share : 1;
  const float3 eye = float3(exp2(lerp(log2(EyeAdjusted()), steps * kEyeStep, share)),
                            lerp(EyeEnclosed(), enclosed, share), sums[0]);
  State.Store4(kEyeAt, uint4(asuint(eye), 1u));
  State.Store3(kHealthAt + kHealthEye * 4, asuint(eye));  // (for the log)
}

#else

uint EyeStops(float shown) {
  return uint((clamp(log2(max(shown, 1e-9)), kEyeLow, kEyeHigh) - kEyeLow) * kEyeFine);
}

struct EyeSees {
  float day, bounced, rest;  // over the picture's white: the day's light, that part of it which came by a wall, the rest
  float raised, falls;       // of all that came by a wall what the eye raises (Raised), and as it falls there (nits)
  bool any, moving;
};
EyeSees EyeLook(float3 origin, float3 direction, uint mask, float3 pre, inout uint state) {
  EyeSees sees = (EyeSees)0;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0;
  ray.TMax = max_distance;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
  q.TraceRayInline(Scene, kAsDrawn, mask, ray);
  q.Proceed();
  sees.any = true;
  if (ThroughCrack(ray, mask, q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? q.CommittedRayT() : 1e30)) return sees;
  if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    sees.day = sky_on != 0 ? SkyShare(direction) * Luminance(BounceSky()) * pre_exposure : 0;
    return sees;
  }
  sees.moving = q.CommittedInstanceIndex() >= environment_instances;
  if (!sees.moving && !q.CommittedTriangleFrontFace()) {
    sees.any = false;
    return sees;
  }
  const float t = q.CommittedRayT();
  const float3 hit = origin + direction * t, normal = HitNormal(q, direction);
  float3 base;
  float metal;
  const float3 albedo = HitMaterialFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                        q.CommittedTriangleBarycentrics(), base, metal);
  const float shows = Luminance(albedo + base * (metal * 0.65)) * pre_exposure;
  const float lift = HitLift(hit, origin, true);
  float3 sun = SunToward(normal);
  if (any(sun > 0) && !SunSeen(hit + normal * lift, normal, 0.0, mask)) sun = 0;
  const float3 lights = LampsOverPiStochastic(hit, normal, lift, mask, pre, state);
  float3 bounced = 0;
  float free = 0;
  g_day = 0;
  if (sees.moving && MovingKept(q, normal, t, state, bounced, free)) {
    g_day = 1 - free;
  } else {
    if (!ProbesIrradianceFast(hit - pre, normal, -direction, state, bounced)) bounced = 0;
    if (sees.moving) bounced *= HemmedIn();
  }
  const float comes = Luminance(bounced);
  sees.falls = comes * Raised(g_day, false);
  sees.raised = shows * sees.falls;
  sees.bounced = shows * comes * g_day;
  sees.day = shows * Luminance(sun) + sees.bounced;
  sees.rest = shows * (Luminance(lights) + comes * (1 - g_day));
  return sees;
}

[numthreads(64, 1, 1)] void Eye(uint id : SV_DispatchThreadID) {
  if (id >= kEyeRays || !ProbesWork()) return;
  const uint frame = rays_and_frame >> 16;
  uint state = Hash(id * 0x9E3779B9u ^ Hash(frame * 0x85EBCA6Bu ^ 0x3E1Eu)), turn = Hash(frame ^ 0x7E3Fu);
  const float z = 1 - 2 * (id + Random(state)) / kEyeRays, phi = 2 * kPi * (frac(id * 0.6180339887) + Random(turn));
  const float r = sqrt(max(0.0, 1 - z * z));
  const float3 direction = float3(r * cos(phi), r * sin(phi), z);
  const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz, pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const EyeSees sees = EyeLook(eye, direction, kStatic | kDynamic, pre, state);
  if (!sees.any || !isfinite(sees.day + sees.rest)) return;
  // How much of the day comes here past what moves, and how much there would be without that (EyeEnclosed).
  EyeSees open = sees;
  if (sees.moving) open = EyeLook(eye, direction, kStatic, pre, state);
  uint ignored;
  State.InterlockedAdd(kEyeSumsAt, 1u, ignored);
  if (open.any && isfinite(open.day)) {
    const uint day = uint(min(open.day, kEyeDayMost) * kEyeFine);
    State.InterlockedAdd(kEyeSumsAt + 4, day, ignored);
    if (!sees.moving) State.InterlockedAdd(kEyeSumsAt + 8, day, ignored);
  }
  [unroll] for (uint k = 0; k < kEyeSteps; ++k) {
    const float shown = sees.rest + sees.day + sees.raised * (EyeRaiseOf(sees.falls, exp2(k * kEyeStep)) - 1);
    State.InterlockedAdd(kEyeSumsAt + 12 + k * 4,
                         EyeStops(shown), ignored);
    State.InterlockedAdd(kEyeSumsAt + 12 + (kEyeSteps + k) * 4,
                         EyeStops(sees.day + sees.bounced * (exp2(-(k * kEyeStep)) - 1)), ignored);
  }
}

#endif
