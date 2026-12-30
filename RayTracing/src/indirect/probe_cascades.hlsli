// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

// How far inside a cascade's reach a world point is, in its cells (ProbesIrradiance): under half a cell, not at all.
float CascadeEdge(Cascade c, float3 world) {
  const float3 offset = world - centre;
  float3 reach = float3(kDims / 2 - 2) - abs(offset) / c.spacing;
  reach.z += offset.z >= 0 ? c.z_shift : -c.z_shift;
  return min(min(reach.x, reach.y), reach.z);
}

// Whether a probe sees a point `d` spacings off, by its mean distance that way and the mean of the square (Chebyshev's
// bound, cubed; `least` for one it cannot see), and DDGI's crushing of a small weight.
float ProbeSees(float2 moments, float d, float least) {
  if (d <= moments.x) return 1;
  const float variance = abs(moments.x * moments.x - moments.y), past = d - moments.x;
  const float chebyshev = variance / (variance + past * past);
  return max(least, chebyshev * chebyshev * chebyshev);
}
float CrushWeight(float weight) {
  weight = max(1e-6, weight);
  if (weight < 0.2) weight *= weight * weight / (0.2 * 0.2);
  return weight;
}

// The probes of cascade `ci` round the world point `world` (its surface's normal `n`, `v` toward the camera or the
// ray's start): their weighted square-root irradiance and their weights. In the pixels' sampling (PROBE_SAMPLE) in two
// sums: the probes on the side of the surface its flat normal `plane` faces (their offset from the point along it above
// -kBehindMargin spacings) and those behind it; elsewhere all in the first.
struct CascadeSums {
  float4 front;
  float front_weights;
  float4 behind;
  float behind_weights;
  float off;  // the trilinear weight of the corners whose probe is off (in geometry; the tests' kShowOff)
};

// The pixels' sampling: the probes behind the surface count by a factor falling from 1 to 0 as the front's share of
// the weight rises from 0 to kFrontShare, so a probe behind a floor lights it only where nothing in front can (session
// 40: the probes below the deck's planks, through the gaps between them, drew the saw-tooth along the seams; judged by
// the G-buffer's normal-mapped normal the test blotched the planks, so by the depth's flat one). Behind means more than
// behind_margin spacings behind its plane (probes build 8, probes.hpp's Settings: build 4's 0.1 counted in front the
// probes left 7-10 cm under the ship's solar panels and deck, which drew session 42's teeth). On the pixels whose surface Kalm's test scene
// holds, nearer the reference than DDGI's every probe (the median -1.2% against -2.4%, the darkest tenth 1.056x against
// 1.054x), at a little steadiness: the probes behind averaged their noise in (relative RMS +3%, the 99.9th percentile
// +7%; build 4, docs/plan.md). Left out at the probes' own rays' hits too it was further (1.122x), so those keep every
// probe. probe_flags (the tests' key in game): kAllProbes, DDGI's every probe; kShowBehind, the share of the weight
// behind as a grey of kShowLevel.
static const float kFrontShare = 0.25;

// `visibility` false (tests: a cheaper lookup at a ray's hit, dropped): no Chebyshev test, the distance maps unread.
// `free_space` true (GatherRayAt's reach endpoint): `world` is at the end of an open ray along `n` (with `v = -n`), not
// a surface; pull `p` back along the verified-open ray instead of stepping forward into an unseen wall, don't bias probe
// weights toward `+n` (past a wall), and don't keep a 5% Chebyshev floor on probes behind a wall.
// Clamps a DDGI probe-lookup lifted point `p` (world space, lifted from `world` along `n`/`v`) against opaque static
// geometry so a hit inside a tight cavity (e.g. behind a pipe or plant facing a thin exterior bulkhead) never pokes
// `p` through a wall onto a sunlit exterior probe. Starts back along the verified-open incoming ray `v` (at most half
// of `ray_t`, never past the ray's origin) to clear the hit triangle itself.
float3 ClampProbeLift(float3 world, float3 p, float3 v, float ray_t, out bool clamped) {
  clamped = false;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float back = min(normal_bias, 0.5 * ray_t);
  const float3 start = world + pre + v * back;
  const float3 lift = (p + pre) - start;
  const float lift_len = length(lift);
  if (!(lift_len > 1e-3)) return p;
  RayDesc qray;
  qray.Origin = start;
  qray.Direction = lift / lift_len;
  qray.TMin = 0;
  qray.TMax = lift_len;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
  q.Proceed();
  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    clamped = true;
    return start - pre + qray.Direction * (0.5 * q.CommittedRayT());
  }
  return p;
}

// True when the segment from `p` (world) to `probe` (world) crosses no opaque static geometry. Used only when
// ClampProbeLift detected an adjacent wall (tight cavities behind pipes/plants), preventing 16x16 distance-map
// filtering or Chebyshev floor weights from leaking exterior sunlight through thin bulkheads.
bool ProbeLineOpen(float3 p, float3 probe) {
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 delta = probe - p;
  const float d = length(delta);
  if (!(d > 1e-3)) return true;
  RayDesc qray;
  qray.Origin = p + pre;
  qray.Direction = delta / d;
  qray.TMin = 0;
  qray.TMax = d;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
  q.Proceed();
  return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

CascadeSums CascadeIrradiance(uint ci, float3 world, float3 n, float3 v, float3 plane, bool visibility = true, bool free_space = false, float ray_t = 1e30) {
  const Cascade c = cascades[ci];
  float3 p = free_space ? world + v * (normal_lift * c.spacing)
                        : world + (n * normal_lift + v * view_lift) * c.spacing;  // lifted off its surface
  bool clamped = false;
#if PROBE_TRACE
  if (!free_space) p = ClampProbeLift(world, p, v, ray_t, clamped);
#endif
  const float3 lattice = p / c.spacing - float3(c.origin);
  const int3 base = int3(floor(lattice));
  const float3 alpha = saturate(lattice - float3(base));
  float4 sum = 0, sum_behind = 0;
  float weights = 0, weights_behind = 0, off = 0;
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
    const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
    const uint index = IndexOfCell(c, cell);
    const ProbeState s = LoadState(index);
    if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) {
      if ((s.flags & kLit) != 0 && all(s.cell == cell)) {
        const float3 tri = lerp(1 - alpha, alpha, float3(corner));
        off += tri.x * tri.y * tri.z;
      }
      continue;
    }
    const float3 probe = float3(cell) * c.spacing + s.offset;
#if PROBE_TRACE
    if (clamped && !ProbeLineOpen(p, probe)) continue;
#endif
    float weight = 1.0;
    if (!free_space) {
      const float3 to_probe = normalize(probe - world);
      const float wrap = (dot(to_probe, n) + 1) * 0.5;
      weight = wrap * wrap + 0.2;
    }
    // Chebyshev: the probe's mean distance (and its square) toward the lifted point against the point's.
    if (visibility) {
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      weight *= ProbeSees(SampleDistance(index, out_of_probe / max(distance, 1e-4)), distance / c.spacing,
                          free_space ? 1e-4 : 0.05);
    }
    weight = CrushWeight(weight);
    const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
    weight *= trilinear.x * trilinear.y * trilinear.z;
    float4 light = max(SampleIrradiance(index, n), 0);
#if PROBE_TRACE  // a cut's first frame, and not its turn yet: the day's light alone, for the rest is the last shot's
    if (OnlyPart(c) && !SeenShot(s.flags) && InPart(c, cell))
      light = float4(light.rgb * (1 - saturate(light.w / max(Luminance(light.rgb), 1e-9))), 0);
#endif
    const float4 root = sqrt(light);
#if PROBE_SAMPLE  // the pixels' sampling: the two sums, behind by the flat normal
    if (dot(probe - world, plane) < -behind_margin * c.spacing) {
      sum_behind += weight * root;
      weights_behind += weight;
      continue;
    }
#endif
    sum += weight * root;
    weights += weight;
  }
  CascadeSums r;
  r.front = sum;
  r.front_weights = weights;
  r.behind = sum_behind;
  r.behind_weights = weights_behind;
  r.off = off;
  return r;
}

// The probes' irradiance over pi at a world point: the finest cascade that holds it, fading to the next over its last
// two cells; false where none does or none of their probes there is lit. A cascade's reach is measured from `centre`
// (cells, each way: half its probes less two), not from its lattice: the lattice moves by whole cells, the camera
// smoothly, and the reach stays a cell inside the lattice wherever the camera is in its cell (the plane of probes just
// scrolled in is never reached; with the lift, the 8 probes round a point within it are all inside the lattice). A
// lattice raised by z_shift cells reaches that much further up and less far down (probes build 9; ao.hlsl's RadiusAt
// measures it alike).
// `plane`: the surface's flat normal, for the pixels' sampling's probes behind it (CascadeIrradiance).
static const float kShowLevel = 2000;  // nits over pi: the share view's white

// `visibility` false (tests): no Chebyshev test. `blend` false (GatherRay's hits): the finest cascade that holds the
// point alone, no fade into the next.
bool ProbesIrradiance(float3 world, float3 n, float3 v, float3 plane, out float3 irradiance, bool visibility = true,
                      bool blend = true, bool free_space = false, float ray_t = 1e30) {
  irradiance = 0;
  float4 light = 0;
  float taken = 0;
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    if (taken >= 1) break;
    float edge = CascadeEdge(cascades[ci], world);
    if (edge < 0.5) continue;
    if (!blend) edge = 2.5;  // its whole share: the next cascade not read
    const CascadeSums r = CascadeIrradiance(ci, world, n, v, plane, visibility, free_space, ray_t);
#if PROBE_SAMPLE
    const float all = r.front_weights + r.behind_weights;
    const float keep = (probe_flags & kAllProbes) != 0 || !(all > 0)
                           ? 1
                           : 1 - saturate(r.front_weights / (kFrontShare * all));
    const float weights = r.front_weights + keep * r.behind_weights;
    if (!(weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float4 root = (r.front + keep * r.behind) / weights;
    light += share * ((probe_flags & kShowOff) != 0      ? kShowLevel * r.off
                      : (probe_flags & kShowBehind) != 0 ? kShowLevel * r.behind_weights / all
                                                         : root * root);
#else  // the probes' own rays' hits: every probe in one sum (the behind sums stay 0), DDGI's
    if (!(r.front_weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float4 root = r.front / r.front_weights;
    light += share * root * root;
#endif
    taken += share;
  }
  if (!(taken > 0)) return false;
  light /= taken;
  irradiance = light.rgb;
  DayOfLight(irradiance, light.w);
  return true;
}

#if FAR_LIGHT
// The shape of the light at a world point in the open, `v` the way back from there, and how much of it falls on a
// surface facing `n`: the eight probes round it in the finest cascade that holds it, each by what it sees of the point
// (a ray's far field asks them the same way).
bool ShapeAt(float3 world, float3 v, float3 n, out LightShape shape, out float4 falls) {
  ShapeBlend blend = (ShapeBlend)0;
  falls = 0;
  [loop] for (uint ci = 0; ci < kCascades && !(blend.weights > 0); ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    const float3 p = world + v * (normal_lift * c.spacing), lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    [loop] for (uint i = 0; i < 8; ++i) {
      const int3 corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const float3 out_of_probe = p - (float3(cell) * c.spacing + s.offset);
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      float weight = CrushWeight(ProbeSees(moments, distance / c.spacing, 1e-4)) *
                     (trilinear.x * trilinear.y * trilinear.z);
      BlendShape(blend, LoadShape(index), weight);
      falls += weight * sqrt(max(SampleIrradiance(index, n), 0));
    }
  }
  if (blend.weights > 0) {
    shape = BlendedShape(blend);
    falls /= blend.weights;
    falls *= falls;
  } else {
    shape = (LightShape)0;
  }
  return blend.weights > 0;
}
#endif

// Fast stochastic 1-probe cascade lookup for Monte Carlo ray hits (GatherRayAt) in a SINGLE unified loop (one
// LoadState / SampleDistance / SampleIrradiance call site to keep VGPR pressure minimal): step 0 tries a corner picked
// with probability equal to its trilinear weight; step 1 retries on the front side of the dominant normal axis if step
// 0 was occluded/behind; steps 2..9 fall back to the exact 8-probe Chebyshev weighted blend (zero light leaking).
bool ProbesIrradianceStochastic(float3 world, float3 n, float3 v, inout uint state, out float3 irradiance,
                                bool free_space = false, float ray_t = 1e30) {
  irradiance = 0;
  const float r0 = Random(state), r1 = Random(state), r2 = Random(state);
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    float3 p = free_space ? world + v * (normal_lift * c.spacing)
                          : world + (n * normal_lift + v * view_lift) * c.spacing;
    bool clamped = false;
    if (!free_space) p = ClampProbeLift(world, p, v, ray_t, clamped);
    const float3 lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    const int3 pick = int3(r0 < alpha.x ? 1 : 0, r1 < alpha.y ? 1 : 0, r2 < alpha.z ? 1 : 0);
    const float3 an = abs(n);
    const int3 front = an.x >= an.y && an.x >= an.z ? int3(n.x >= 0 ? 1 : 0, pick.y, pick.z)
                     : an.y >= an.z                 ? int3(pick.x, n.y >= 0 ? 1 : 0, pick.z)
                                                    : int3(pick.x, pick.y, n.z >= 0 ? 1 : 0);
    float4 sum = 0;
    float weights = 0;
    [loop] for (uint step = 0; step < 10; ++step) {
      int3 corner;
      if (step == 0) {
        corner = pick;
      } else if (step == 1) {
        if (free_space || all(front == pick)) continue;
        corner = front;
      } else {
        const uint i = step - 2;
        corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      }
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const float3 probe = float3(cell) * c.spacing + s.offset;
      if (step < 2 && !free_space && dot(probe - world, n) <= 0) continue;
      if (clamped && !ProbeLineOpen(p, probe)) continue;
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float d = distance / c.spacing;
      if (step < 2) {
        if (d <= moments.x) {
          const float4 light = max(SampleIrradiance(index, n), 0);
          irradiance = light.rgb;
          DayOfLight(irradiance, light.w);
          return true;
        }
        continue;
      }
      float weight = 1.0;
      if (!free_space) {
        const float wrap = (dot(normalize(probe - world), n) + 1) * 0.5;
        weight = wrap * wrap + 0.2;
      }
      weight = CrushWeight(weight * ProbeSees(moments, d, (free_space || clamped) ? 1e-4 : 0.05));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      weight *= trilinear.x * trilinear.y * trilinear.z;
      sum += weight * sqrt(max(SampleIrradiance(index, n), 0));
      weights += weight;
    }
    if (weights > 0) {
      const float4 root = sum / weights;
      irradiance = root.rgb * root.rgb;
      DayOfLight(irradiance, root.w * root.w);
      return true;
    }
  }
  return false;
}

// Zero-raytrace stochastic 1-probe cascade lookup for lean SHaRC passes (cold misses & dynamic contact hits):
// identical trilinear-stochastic + 8-probe Chebyshev fallback as ProbesIrradianceStochastic without ClampProbeLift.
bool ProbesIrradianceFast(float3 world, float3 n, float3 v, inout uint state, out float3 irradiance) {
  irradiance = 0;
  const float r0 = Random(state), r1 = Random(state), r2 = Random(state);
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    const float3 p = world + (n * normal_lift + v * view_lift) * c.spacing;
    const float3 lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    const int3 pick = int3(r0 < alpha.x ? 1 : 0, r1 < alpha.y ? 1 : 0, r2 < alpha.z ? 1 : 0);
    const float3 an = abs(n);
    const int3 front = an.x >= an.y && an.x >= an.z ? int3(n.x >= 0 ? 1 : 0, pick.y, pick.z)
                     : an.y >= an.z                 ? int3(pick.x, n.y >= 0 ? 1 : 0, pick.z)
                                                    : int3(pick.x, pick.y, n.z >= 0 ? 1 : 0);
    float4 sum = 0;
    float weights = 0;
    [loop] for (uint step = 0; step < 10; ++step) {
      int3 corner;
      if (step == 0) {
        corner = pick;
      } else if (step == 1) {
        if (all(front == pick)) continue;
        corner = front;
      } else {
        const uint i = step - 2;
        corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      }
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const float3 probe = float3(cell) * c.spacing + s.offset;
      if (step < 2 && dot(probe - world, n) <= 0) continue;
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float d = distance / c.spacing;
      if (step < 2) {
        if (d <= moments.x) {
          const float4 light = max(SampleIrradiance(index, n), 0);
          irradiance = light.rgb;
          DayOfLight(irradiance, light.w);
          return true;
        }
        continue;
      }
      const float wrap = (dot(normalize(probe - world), n) + 1) * 0.5;
      float weight = CrushWeight((wrap * wrap + 0.2) * ProbeSees(moments, d, 0.05));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      weight *= trilinear.x * trilinear.y * trilinear.z;
      sum += weight * sqrt(max(SampleIrradiance(index, n), 0));
      weights += weight;
    }
    if (weights > 0) {
      const float4 root = sum / weights;
      irradiance = root.rgb * root.rgb;
      DayOfLight(irradiance, root.w * root.w);
      return true;
    }
  }
  return false;
}
