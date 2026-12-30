// SPDX-License-Identifier: MIT
// Included by probes.hlsl for PROBE_BLEND.

groupshared float4 g_rays[kMaxRays];        // the probe's turned rays: the day's light, signed distance
groupshared float3 g_rest[kMaxRays];        // the light that is not the day's
groupshared float g_cut[kMaxRays];          // 1 where a cut changed the lamps
groupshared float3 g_directions[kMaxRays];  // and their directions
groupshared float g_fixed[kFixedRays];      // its fixed rays' signed distances (the state's)
groupshared float4 g_irradiance[kIrradianceInside * kIrradianceInside];  // and what of it is not the day's
groupshared float2 g_distance[kDistanceInside * kDistanceInside];

// What a texel of the irradiance maps keeps of its updates (probes_common.hlsli, "Each irradiance texel's hysteresis"):
// the day's light and what is not (lamps, fires, what glows), w and u, and how many updates each of the two means is made
// of.
struct TexelMean {
  float3 day, rest;
  float w, u, n, n_rest;
};
TexelMean LoadMean(uint at) {
  const uint4 a = Irradiance.Load4(at), b = Irradiance.Load4(at + 16);
  TexelMean m;
  m.day = asfloat(a.xyz);
  m.rest = asfloat(uint3(a.w, b.xy));
  m.w = f16tof32(b.z);
  m.u = f16tof32(b.z >> 16);
  m.n = float(b.w & 0xFFFFu);
  m.n_rest = float(b.w >> 16);
  return m;
}
void StoreMean(uint at, TexelMean m) {
  Irradiance.Store4(at, uint4(asuint(m.day), asuint(m.rest.r)));
  Irradiance.Store4(at + 16, uint4(asuint(m.rest.gb), f32tof16(m.w) | f32tof16(min(m.u, 60000.0)) << 16,
                                   uint(m.n) | uint(m.n_rest) << 16));
}

static const uint kDistanceTexels = kDistanceInside * kDistanceInside;        // threads 0-195
static const uint kIrradianceTexels = kIrradianceInside * kIrradianceInside;  // threads 196-231
static const uint kIrradianceBorderFirst = 64;  // the distance map's 60 border texels on threads 0-59, these after
// The threads of the shape and the state. Threads run in waves of 32 and more, and a wave with two parts' threads in it
// does one after the other: next to those of the irradiance the state's thread held up its whole group, and the pass took a
// fifth longer (2026-12-28). So each has a wave that the others leave alone.
static const uint kShapeThread = 128, kStateThread = 160;

// A border texel's source inside the map of `side` texels (octahedral: an edge mirrored about its middle, a corner from
// the opposite corner).
uint2 BorderSource(uint2 b, uint side) {
  const uint last = side - 1;
  if (b.x == 0 && b.y == 0) return uint2(side - 2, side - 2);
  if (b.x == last && b.y == 0) return uint2(1, side - 2);
  if (b.x == 0 && b.y == last) return uint2(side - 2, 1);
  if (b.x == last && b.y == last) return uint2(1, 1);
  if (b.y == 0) return uint2(last - b.x, 1);
  if (b.y == last) return uint2(last - b.x, side - 2);
  if (b.x == 0) return uint2(1, last - b.y);
  return uint2(side - 2, last - b.y);
}

// The b-th of a map's 4 (side - 1) border texels: the top row, the bottom row, then the left and right columns.
uint2 BorderTexel(uint b, uint side) {
  if (b < side) return uint2(b, 0);
  if (b < 2 * side) return uint2(b - side, side - 1);
  const uint i = b - 2 * side;
  return i < side - 2 ? uint2(0, i + 1) : uint2(side - 1, i - (side - 2) + 1);
}

// The share of a mean of `n` updates that the next takes, one that is `worth` as many: kLearnBy / (n + kLearnBy) for
// each of them at first, and never less than 1 - `keeps`.
// `rounds` counts actual passes in this cell. More samples than that mean the probe got extra rays.
// Once past the initial light, weight them by ray count, even on the later ordinary passes. Otherwise a
// 64-ray pass after the burst displaces almost three times its share of the hard-won mean.
float ShareOfNext(float n, float worth, float keeps, uint rounds) {
  const float to = n + worth;
  const bool learning = n < kLearnUpdates && (n <= kAfreshUpdates || n <= rounds);
  const float share = learning ? 1 - n * (n + 1) * (n + 2) / (to * (to + 1) * (to + 2)) : worth / to;
  return max(share, 1 - pow(keeps, worth));
}
// An update's light, `day` and `rest`, into a texel's two means. `begins`: that light is another than the texel's, by a
// cut or a new way to light the scene; sun_moves, lamps_change: it is told that the one or the other changes just now.
void TakeIn(inout TexelMean m, float3 day, float3 rest, bool begins, bool sun_moves, bool lamps_change, uint rounds) {
  const float worth = max(float(rays) / kUpdateRays, 1);  // (more rays than in play: as many updates at once)
  const float forgets = 1 - pow(sun_moves || lamps_change ? kToldWindow : kWindow, worth);
  const float slow = clamp(1 - 2 * kNoiseTarget * kNoiseTarget / max(m.u, 1e-8), hysteresis, kMaxHysteresis);
  const float day_share = ShareOfNext(m.n, worth, sun_moves ? hysteresis : slow, rounds);
  // A lamp cut can restart only n_rest. The cell's old pass count then says nothing about how
  // many rays lit these new lamps. On extra passes, let ShareOfNext weight them by ray count
  // after the first few samples, as it does when the whole cell starts anew.
  const uint rest_rounds = worth > 1 && m.n_rest < m.n ? 0 : rounds;
  const float rest_share = ShareOfNext(m.n_rest, worth, lamps_change ? hysteresis : slow, rest_rounds);
  const float before = max(Luminance(m.day + m.rest), 1e-3);
  const float day_off = Luminance(day - m.day), rest_off = Luminance(rest - m.rest);
  const float off = day_off + rest_off - m.w * before;  // this update from the window's mean, nits
  // How far the window's mean will be from the texel. (A young mean is its own window: it adds nothing.)
  const float window = (1 - max(forgets, day_share)) * m.w * before + max(forgets - day_share, 0) * day_off +
                       max(forgets - rest_share, 0) * rest_off;
  m.day = lerp(m.day, day, day_share);
  m.rest = lerp(m.rest, rest, rest_share);
  const float now = max(Luminance(m.day + m.rest), 1e-3);
  m.w = window / now;
  // The spread of an update, learned anew with a young mean. It is a share of the light there is now, and taken from the
  // one before to that: a texel on its way up from next to nothing kept a spread many times its light, and found no
  // change in it (a dark room opened on the day had a quarter of that light after 90 updates; now it has 0.8).
  float spread = m.u * before * before;
  if (!begins && m.n_rest >= kSpreadFrom)
    spread += (off * off * worth - spread) *
              max(1 - kSpreadMemory, 1 / (m.n_rest - kSpreadFrom + 1 + min(m.n - m.n_rest, kAgainUpdates)));
  m.u = spread / (now * now);
  const float sure =
      max(kChangeSure * sqrt(forgets / (2 - forgets) * max(m.u, kSpreadFloor) / worth), kChangeLeast);
  if (m.w > sure || m.w < exp(-sure * (1 + sure)) - 1) {
    const bool young = rest_share >= forgets;  // (then the news is of the day's light alone)
    const float to = clamp(1 + (young ? window / max(Luminance(m.day), 1e-3) : m.w), 0.02, 50.0);
    m.day *= to;
    if (!young) m.rest *= to;
    m.u /= max(to * to, 1.0);
    m.w = 0;
    m.n = min(m.n, kAgainUpdates);
    m.n_rest = min(m.n_rest, kAgainUpdates);
  }
  m.day = min(m.day, kMaxIrradiance);
  m.rest = min(m.rest, kMaxIrradiance);
  m.n = min(m.n + worth, kMostUpdates);
  m.n_rest = min(m.n_rest + worth, kMostUpdates);
}

// A thread group an updated probe, a thread a texel: each thread one pass over the probe's rays, which wait in group
// memory with their directions.
[numthreads(256, 1, 1)] void Blend(uint3 group : SV_GroupID, uint flat : SV_GroupIndex) {
  if (!ProbesWork()) return;  // the whole group alike
  const uint k = group.x;
  uint ci, p;
  int3 cell;
  if (!UpdatedProbe(k, ci, p, cell)) return;
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  if (!fresh && !InPart(c, cell)) return;  // (Trace the same; the whole group alike)
  for (uint r = flat; r < rays; r += 256) {
    const RayFound ray = RayOf(Rays.Load4((k * RayStride() + r) * 16));
    g_rays[r] = float4(ray.day, ray.distance);
    g_rest[r] = ray.rest;
    g_cut[r] = ray.cut ? 1.0 : 0.0;
    g_directions[r] = ProbeRayDirection(r);
  }
  if (flat < kFixedRays) g_fixed[flat] = asfloat(Rays.Load((k * RayStride() + rays + flat) * 16 + 12));
  GroupMemoryBarrierWithGroupSync();
  // The running mean's share, n / (n + 1) after n updates in its cell, up to the hysteresis (the first update whole):
  // each update carries one more bounce, which the 0.97 alone took about 33 updates to let in (session 40: the light
  // "took a second to stabilize").
  const float h = fresh ? 0 : min(hysteresis, float(s.updates) / float(s.updates + 1));
  const uint lights = (responsive >> kLightShift) & 255u;  // the changes so far
  // The sun moves, or a lamp in the rays' reach came or went.
  const bool sun_moves = (responsive & 1u) != 0, lamps_change = (s.flags & kLampMarked) != 0;
  const bool told = sun_moves || lamps_change;
  if (flat < kDistanceTexels) {
    // Distance: the mean distance and its square in spacings, weighted by the cosine to the 50th power.
    const uint2 t = uint2(flat % kDistanceInside, flat / kDistanceInside);
    const float3 d = TexelDirection(t, kDistanceInside);
    float2 sum = 0;
    float weights = 0;
    for (uint r = 0; r < rays; ++r) {
      const float cosine = dot(d, g_directions[r]);
      if (cosine <= 0) continue;
      const float w = pow(cosine, 50);
      const float x = min(abs(g_rays[r].w) / c.spacing, kDistanceCap);
      sum += w * float2(x, x * x);
      weights += w;
    }
    const uint2 texel = t + 1;
    float2 result = weights > 0 ? sum / weights : float2(kDistanceCap, kDistanceCap * kDistanceCap);
    if (!fresh) result = lerp(result, DistanceTexel(p, texel), h);
    g_distance[flat] = result;
    Distance.Store(p * kDistanceBytes + (texel.y * kDistanceSide + texel.x) * 4,
                   f32tof16(result.x) | (f32tof16(result.y) << 16));
  } else if (flat < kDistanceTexels + kIrradianceTexels) {
    // Irradiance: the cosine-weighted mean radiance of the rays that met no back face, the day's light and the rest.
    const uint i = flat - kDistanceTexels;
    const uint2 t = uint2(i % kIrradianceInside, i / kIrradianceInside);
    const float3 d = TexelDirection(t, kIrradianceInside);
    float3 day = 0, rest = 0;
    float cut = 0, weights = 0;  // what of them met other lamps than before a cut
    for (uint r = 0; r < rays; ++r) {
      const float w = dot(d, g_directions[r]);
      if (g_rays[r].w < 0 || w <= 0) continue;
      day += w * g_rays[r].rgb;
      rest += w * g_rest[r];
      cut += w * g_cut[r];
      weights += w;
    }
    const float over = weights > 0 ? 1 / weights : 0;
    day *= over;
    rest *= over;
    cut *= over;
    float4 result = float4(day + rest, Luminance(rest));
    if ((probe_flags & kAdaptive) != 0) {
      const uint at = kTexelMoments + p * kMomentsBytes + i * kTexelMeanBytes;
      TexelMean m = (TexelMean)0;
      bool begins = false;
      if (!fresh) {
        m = LoadMean(at);
        const bool other_light = ((s.flags >> kLightShift) & 255u) != lights;
        begins = other_light || cut > 0;
        if (other_light) m.n = min(m.n, kAfreshUpdates);
        if (begins) m.n_rest = min(m.n_rest, cut >= kOtherLamps ? 0 : kAfreshUpdates);
        // (And a short window's mean: too rough for the long one's test.)
        if (begins || (!told && (s.flags & kTold) != 0)) m.w = 0;
      }
      TakeIn(m, day, rest, begins, sun_moves, lamps_change, s.updates);
      StoreMean(at, m);
      result = float4(m.day + m.rest, Luminance(m.rest));
    } else if (!fresh) {
#if FIXED_FP32
      // The offline fixed-hysteresis control can reuse the adaptive mean's otherwise idle storage.
      const float4 old = asfloat(Irradiance.Load4(kTexelMoments + p * kMomentsBytes + i * kTexelMeanBytes));
#else
      const float4 old = IrradianceTexel(p, t + 1);
#endif
      const float4 delta = result - old;
      if (Luminance(delta.rgb) > 4 * max(Luminance(old.rgb), 1e-3)) result = old + delta * 0.25;  // a sudden jump damped
      // The hysteresis as it is, whatever the change: lowered for a change of more than a quarter (DDGI's way to follow a
      // change of light at once), an interior's updates, whose few rays to its windows make each a quarter off, lowered
      // it most of the time and the light drifted in slow waves (session 41; build 6: the drift in Kalm's covered places
      // 2.4% -> 0.6%).
      result = lerp(result, old, h);
    }
    g_irradiance[i] = min(result, kMaxIrradiance);
#if FIXED_FP32
    // Seed on fresh updates too. Pixels and subsequent bounces still read the normal packed map.
    if ((probe_flags & kAdaptive) == 0)
      Irradiance.Store4(kTexelMoments + p * kMomentsBytes + i * kTexelMeanBytes, asuint(g_irradiance[i]));
#endif
  }
  GroupMemoryBarrierWithGroupSync();
  // The irradiance map's own texels, for the pixels to read.
  if (flat >= kDistanceTexels && flat < kDistanceTexels + kIrradianceTexels) {
    const uint i = flat - kDistanceTexels;
    const uint2 texel = 1 + uint2(i % kIrradianceInside, i / kIrradianceInside);
    Irradiance.Store2(p * kIrradianceBytes + (texel.y * kIrradianceSide + texel.x) * 8, TexelPack(g_irradiance[i]));
  }
  // The borders, from the interior just written (group memory): a thread a border texel.
  if (flat < 4 * (kDistanceSide - 1)) {
    const uint2 b = BorderTexel(flat, kDistanceSide);
    const uint2 from = BorderSource(b, kDistanceSide) - 1;
    const float2 v = g_distance[from.y * kDistanceInside + from.x];
    Distance.Store(p * kDistanceBytes + (b.y * kDistanceSide + b.x) * 4, f32tof16(v.x) | (f32tof16(v.y) << 16));
  }
  if (flat >= kIrradianceBorderFirst && flat < kIrradianceBorderFirst + 4 * (kIrradianceSide - 1)) {
    const uint2 b = BorderTexel(flat - kIrradianceBorderFirst, kIrradianceSide);
    const uint2 from = BorderSource(b, kIrradianceSide) - 1;
    Irradiance.Store2(p * kIrradianceBytes + (b.y * kIrradianceSide + b.x) * 8,
                      TexelPack(g_irradiance[from.y * kIrradianceInside + from.x]));
  }
  // The shape of its light, read off the same texels: for what characters take and mirror of it (far_light.hlsli).
  if (flat == kShapeThread) {
    ShapeSums sums = (ShapeSums)0;
    for (uint i = 0; i < kIrradianceTexels; ++i)
      ShapeAdd(sums, TexelDirection(uint2(i % kIrradianceInside, i / kIrradianceInside), kIrradianceInside),
               g_irradiance[i]);
    StoreShape(p, ShapeOf(sums));
  }
  // Its state, from its fixed rays alone (RTXGI's; Majercik 2021's rules), by a thread the texels leave idle: a still
  // scene answers it the same way every update.
  if (flat == kStateThread) {
    uint back_faces = 0;
    float nearest_back = 1e30, nearest_front = 1e30, farthest_front = 0;
    float3 back_direction = 0, front_direction = 0, far_direction = 0;
    for (uint f = 0; f < kFixedRays; ++f) {
      const float w = g_fixed[f];
      const float3 d = FixedRayDirection(f);
      if (w < 0) {
        ++back_faces;
        if (-w < nearest_back) {
          nearest_back = -w;
          back_direction = d;
        }
        continue;
      }
      const float t = min(w, probe_max_distance);  // a miss: as far as a ray goes
      if (t < nearest_front) {
        nearest_front = t;
        front_direction = d;
      }
      if (t > farthest_front) {
        farthest_front = t;
        far_direction = d;
      }
    }
    ProbeState n = s;
    if (fresh) {
      n.offset = 0;
      n.updates = 0;
    }
    const bool inside = back_faces * 4 > kFixedRays;
    if (n.updates < kRelocateUpdates) {
      const float min_front = kMinFrontFace * c.spacing;
      float3 offset = n.offset;
      if (inside) {
        if (nearest_back < 1e30) offset += back_direction * (nearest_back + 0.5 * min_front);  // out through it
      } else if (nearest_front < min_front) {
        // Off a surface too near: toward the farthest front face, and only when that is away from the nearest (a move
        // toward the nearest would go through it).
        if (dot(front_direction, far_direction) <= 0) offset += far_direction * min(farthest_front, min_front);
      } else {
        const float back = min(nearest_front - min_front, length(offset));  // back toward its cell's point
        if (back > 0) offset -= normalize(offset) * back;
      }
      if (all(abs(offset) <= kMaxOffset * c.spacing)) n.offset = offset;  // a move kept only within kMaxOffset
    }
    // Off while in geometry or too near a front face (probes build 8), judged from where this update's fixed rays
    // started: a probe that relocation moves clear is on from its next update; one that cannot leave stays off.
    const bool near_surface = nearest_front < too_near;
    const bool active = !inside && !near_surface;
    n.flags = kLit | (active ? kActive : 0) | (told ? kTold : 0) | (lights << kLightShift) |
              ((responsive >> kShotShift) & kSeenShots) << kSeenShotShift;
    n.cell = cell;
    n.updates = n.updates + 1;
    StoreState(p, n);
  }
}
