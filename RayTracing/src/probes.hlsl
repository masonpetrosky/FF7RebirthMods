// Stage 5's light (docs/plan.md, stage 5, "Step 2, revised after session 37"): dynamic irradiance probes, DDGI's
// (Majercik et al. 2019, "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields"; 2021, "Scaling
// Probe-Based Real-Time Dynamic Global Illumination for Production"), the real-time form of the game's own probe bake.
// Three cascades of kDims probes round the camera (src/probes.cpp places them: each cascade's lattice starts at the
// cell `origin`, cells `spacing` apart in world space; a probe's storage slot is its cell modulo kDims, so the lattice
// scrolls with the camera and only the probes scrolled in start afresh: a probe's state names the cell it holds).
//   Trace (PROBE_TRACE): the probes updated this frame (a cascade's probes whose index modulo its period is this frame's
//       phase), `rays` rays each (a spherical Fibonacci set turned by the frame's rotation), into the environment alone
//       (kStatic: what moves would make probes flicker). At a front face: its albedo x (the sun through a shadow ray +
//       the game's lamps, each through one (lamps.hlsli) + the probes' own irradiance there: every bounce, over
//       updates) / pi; at an opaque back face its distance alone,
//       negative (the probe is in geometry); a masked surface's back is a front (two-sided foliage); a miss: the sky
//       (gi.hlsl's Level). Then kFixedRays rays of a set that never turns, their signed distance alone: the probe's
//       state's (RTXGI's fixed rays; session 38: decided from the turned rays, a probe at the market switched itself off
//       and on from update to update, and the light round it pulsed). Into Rays: float4 (radiance, signed distance) a
//       ray, rays + kFixedRays a probe.
//   Blend (PROBE_BLEND): a thread group an updated probe. Its 6 x 6 irradiance texels: the rays' radiance weighted by
//       the cosine to the texel's direction (the cosine-weighted mean radiance: irradiance over pi), its 14 x 14
//       distance texels: the distance and its square (in spacings, at most kDistanceCap) weighted by the cosine to the
//       50th power; each blended with the probe's previous by the hysteresis (none for a probe taking a new cell, the
//       running mean's n / (n + 1) over its first updates up to it, a sudden jump damped; no less for a big change:
//       an interior's noisy updates set that off most of the time and the light followed the noise, the probes' build
//       6), then the borders copied (octahedral: an edge mirrored about its middle, a corner from the opposite one) so
//       a bilinear lookup never wraps; the turned rays alone (fixed
//       directions blended in every update would print their pattern into the maps). Its state, from the fixed rays
//       alone, so a still scene answers it the same way every update: classification (off while more than a quarter of
//       them meet back faces: in geometry, or while one meets a front face nearer than too_near cm: on a surface or in
//       a gap) and, during its first kRelocateUpdates updates in its cell, relocation
//       (Majercik 2021: out through the nearest back face when inside; off a front face nearer than kMinFrontFace
//       spacings, toward the farthest front face; back toward its cell's point when nothing is near; a move kept only
//       within kMaxOffset spacings); then it stays put.
//   Sample (PROBE_SAMPLE): per pixel of the view rect, its surface's irradiance over pi from the probes: the finest
//       cascade that holds the point (fading to the next over its last two cells, measured from the camera's own point
//       so the fade moves smoothly as the lattice scrolls by whole cells); the 8 probes round it weighted by their
//       trilinear position, their facing ((1 + cos)^2 / 4 + 0.2), their Chebyshev visibility from the point lifted off
//       its surface (normal_lift along the normal, view_lift toward the camera, in spacings), small weights crushed,
//       those behind its flat surface only where those in front cannot light it (CascadeIrradiance); their
//       irradiance blended as its square root. B = PreExposure x it, the marker in alpha (composite_patch's
//       kProbes takes it for the game's probe light); where no cascade holds the point or no probe there is lit, B
//       stays as SampleGI wrote it (the game's light). ACCUMULATE=1, the tests' form: added into Out (float4, .w 1).
//   Gather (PROBE_GATHER, tests only): the light gathered at the reference's pixels by rays of their own, the probes
//       taking every later bounce (the screen probes' brief, step 1).
// All three do nothing in a frame whose view our scene does not fit (scene_fit.hlsl's verdict, u8) or before the sky's
// first update (ProbesWork).
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

#if PROBE_TRACE

// A row of thread groups an updated probe (k), its rays along the row (a dispatch's groups are at most 65,535 each way:
// every probe in a frame, the tests' convergence, would be 98,304 groups in one row): its turned rays, then its fixed
// ones (their signed distance alone).
[numthreads(64, 1, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint k = id.y, r = id.x;
  if (k >= updated || r >= RayStride() || !ProbesWork()) return;
  const bool fixed = r >= rays;
  uint ci, p;
  int3 cell;
  UpdatedProbe(k, ci, p, cell);
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world = world + this
  RayDesc ray;
  ray.Origin = float3(cell) * c.spacing + (fresh ? 0 : s.offset) + pre;
  ray.Direction = fixed ? FixedRayDirection(r - rays) : ProbeRayDirection(r);
  ray.TMin = 0;
  ray.TMax = probe_max_distance;
  // The environment alone; a masked surface's hit remembered (its back is a front: two-sided foliage).
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  float3 radiance = 0;
  float distance = probe_max_distance;
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    const bool masked = t == masked_t;
    if (!query.CommittedTriangleFrontFace() && !masked) {
      distance = -t;  // inside geometry
    } else if (fixed) {
      distance = t;   // the state's ray: no light
    } else {
      distance = t;
      const float3 hit = ray.Origin + ray.Direction * t;
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      float3 normal, albedo;
      const float bias = normal_bias + normal_scale * length(hit - camera);
      const float3 sun = HitSunOverPi(query, ray.Direction, hit, bias, kStatic, normal, albedo);
      bool marked = false;
      const float3 lamps = LampsOverPi(hit, normal, bias, kStatic, pre, marked);
      if (marked) State.InterlockedOr(p * kStateBytes + 12, kLampMarked);  // ProbeState's flags (lamps build 4)
      float3 bounced = 0;
      if ((probe_flags & kOneBounce) == 0) ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced);
      radiance = albedo * (sun + lamps + bounced);
    }
  } else if (sky_on != 0 && !fixed) {
    radiance = SkyShare(ray.Direction) * asfloat(SkyLevelIn.Load3(0));
  }
  if (!all(isfinite(radiance))) radiance = 0;  // a degenerate hit: one NaN blended in would stay in the probe
  Rays.Store4((k * RayStride() + r) * 16, asuint(float4(radiance, distance)));
}

#elif PROBE_BLEND

groupshared float4 g_rays[kMaxRays];        // the probe's turned rays: radiance, signed distance
groupshared float3 g_directions[kMaxRays];  // and their directions
groupshared float g_fixed[kFixedRays];      // its fixed rays' signed distances (the state's)
groupshared float3 g_irradiance[kIrradianceInside * kIrradianceInside];
groupshared float2 g_distance[kDistanceInside * kDistanceInside];

static const uint kDistanceTexels = kDistanceInside * kDistanceInside;        // threads 0-195
static const uint kIrradianceTexels = kIrradianceInside * kIrradianceInside;  // threads 196-231
static const uint kIrradianceBorderFirst = 64;  // the distance map's 60 border texels on threads 0-59, these after
static const uint kStateThread = 255;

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

// A thread group an updated probe, a thread a texel: each thread one pass over the probe's rays, which wait in group
// memory with their directions.
[numthreads(256, 1, 1)] void Blend(uint3 group : SV_GroupID, uint flat : SV_GroupIndex) {
  if (!ProbesWork()) return;  // the whole group alike
  const uint k = group.x;
  uint ci, p;
  int3 cell;
  UpdatedProbe(k, ci, p, cell);
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  for (uint r = flat; r < rays; r += 256) {
    g_rays[r] = asfloat(Rays.Load4((k * RayStride() + r) * 16));
    g_directions[r] = ProbeRayDirection(r);
  }
  if (flat < kFixedRays) g_fixed[flat] = asfloat(Rays.Load((k * RayStride() + rays + flat) * 16 + 12));
  GroupMemoryBarrierWithGroupSync();
  // The running mean's share, n / (n + 1) after n updates in its cell, up to the hysteresis (the first update whole):
  // each update carries one more bounce, which the 0.97 alone took about 33 updates to let in (session 40: the light
  // "took a second to stabilize").
  const float h = fresh ? 0 : min(hysteresis, float(s.updates) / float(s.updates + 1));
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
    // Irradiance: the cosine-weighted mean radiance of the rays that met no back face.
    const uint i = flat - kDistanceTexels;
    const uint2 t = uint2(i % kIrradianceInside, i / kIrradianceInside);
    const float3 d = TexelDirection(t, kIrradianceInside);
    float3 sum = 0;
    float weights = 0;
    for (uint r = 0; r < rays; ++r) {
      const float4 ray = g_rays[r];
      const float w = dot(d, g_directions[r]);
      if (ray.w < 0 || w <= 0) continue;
      sum += w * ray.rgb;
      weights += w;
    }
    const uint2 texel = t + 1;
    float3 result = weights > 0 ? sum / weights : 0;
    const bool adaptive = (probe_flags & kAdaptive) != 0;
    const uint at = kTexelMoments + p * kMomentsBytes + i * 16;  // with kAdaptive: the texel, v and m
    if (!fresh) {
      const float3 old = adaptive ? asfloat(Irradiance.Load3(at)) : IrradianceTexel(p, texel), delta = result - old;
      const float scale = max(Luminance(old), 1e-3);
      if (!adaptive && Luminance(delta) > 4 * scale) result = old + delta * 0.25;  // a sudden jump damped
      float texel_h = h;
      if (adaptive) {
        // Probes build 7: slower where this texel's updates scatter (lamps at night, an interior's few rays to its
        // windows), the base where they agree or the light changes.
        const uint word = Irradiance.Load(at + 12);
        const float v = f16tof32(word), m = f16tof32(word >> 16);
        const float d = (Luminance(result) - Luminance(old)) / scale;
        const bool learning = s.updates < kLearnUpdates;
        const bool change = responsive != 0 || (s.flags & kLampMarked) != 0 ||
                            (!learning && abs(m) > 3 * sqrt(0.11 * max(v, kSpreadFloor)));
        if (!learning && !change)
          texel_h = min(clamp(1 - 2 * kNoiseTarget * kNoiseTarget / max(v, 1e-8), hysteresis, kMaxHysteresis),
                        float(s.updates) / float(s.updates + 1));
        const float v_next = change ? v : lerp(d * d, v, 0.9), m_next = lerp(d, m, 0.8);
        Irradiance.Store(at + 12,
                         f32tof16(min(v_next, 60000.0)) | (f32tof16(clamp(m_next, -60000.0, 60000.0)) << 16));
      }
      // The hysteresis as it is, whatever the change: lowered for a change of more than a quarter (DDGI's way to follow
      // a change of light at once), an interior's updates, whose few rays to its windows make each a quarter off,
      // lowered it most of the time and the light drifted in slow waves (session 41; build 6: the drift in Kalm's
      // covered places 2.4% -> 0.6%). A real change now comes in at the hysteresis's pace.
      result = lerp(result, old, texel_h);
    } else if (adaptive) {
      Irradiance.Store(at + 12, 0);  // a fresh texel's moments start afresh
    }
    result = min(result, kMaxIrradiance);
    if (adaptive) Irradiance.Store3(at, asuint(result));
    g_irradiance[i] = result;
    Irradiance.Store2(p * kIrradianceBytes + (texel.y * kIrradianceSide + texel.x) * 8,
                      uint2(f32tof16(result.r) | (f32tof16(result.g) << 16), f32tof16(result.b)));
  }
  GroupMemoryBarrierWithGroupSync();
  // The borders, from the interior just written (group memory): a thread a border texel.
  if (flat < 4 * (kDistanceSide - 1)) {
    const uint2 b = BorderTexel(flat, kDistanceSide);
    const uint2 from = BorderSource(b, kDistanceSide) - 1;
    const float2 v = g_distance[from.y * kDistanceInside + from.x];
    Distance.Store(p * kDistanceBytes + (b.y * kDistanceSide + b.x) * 4, f32tof16(v.x) | (f32tof16(v.y) << 16));
  } else if (flat >= kIrradianceBorderFirst && flat < kIrradianceBorderFirst + 4 * (kIrradianceSide - 1)) {
    const uint2 b = BorderTexel(flat - kIrradianceBorderFirst, kIrradianceSide);
    const uint2 from = BorderSource(b, kIrradianceSide) - 1;
    const float3 v = g_irradiance[from.y * kIrradianceInside + from.x];
    Irradiance.Store2(p * kIrradianceBytes + (b.y * kIrradianceSide + b.x) * 8,
                      uint2(f32tof16(v.r) | (f32tof16(v.g) << 16), f32tof16(v.b)));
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
    n.flags = kLit | (inside || near_surface ? 0 : kActive);
    n.cell = cell;
    n.updates = n.updates + 1;
    StoreState(p, n);
  }
}

#elif PROBE_SAMPLE

[numthreads(8, 8, 1)] void Sample(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y || !ProbesWork()) return;  // the game's light stays
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;  // the sky
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) return;  // SampleGI's not valid here: left as it is
#endif
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 toward_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  float3 irradiance;
  if (!ProbesIrradiance(s.surface - pre, s.normal, toward_camera, s.geometric, irradiance))
    return;  // the game's light here
#if ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(irradiance * pre_exposure, 2);
#endif
}

#elif PROBE_GATHER

// Tests only (tests/probes_test.cpp --gather; docs/plan.md, stage 5, "Screen probes", step 1): the light gathered at
// the pixels with the probes for every later bounce, as screen probes would take it. At every `samples_pitch`-th pixel
// of the view rect each way (the reference's pixels: tests/gi_reference.hlsl, Paths), rays_and_frame's low 16 bits of
// rays from the pixel's surface as the reference's first ray (uniform over the shading normal's hemisphere, mirrored
// above the geometric surface, weight 2 cos), into the environment alone; at a front face what a probe's ray takes there
// (Trace: its albedo x (the sun through a shadow ray + the lamps + the probes' irradiance)), at an opaque back face
// nothing, at a miss the sky. Sums into Out (float4 a reference pixel, out_pitch a row: .w counts the rays). The
// probes' constants as the last update's. GATHER_HITS=2: one more bounce traced (cosine-weighted off the first hit, its
// albedo the weight, as the reference's paths) before the probes take the rest.
#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
[numthreads(8, 8, 1)] void Gather(uint3 id : SV_DispatchThreadID) {
  const uint step = samples_pitch;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y || !ProbesWork()) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const uint samples = rays_and_frame & 0xFFFFu, dispatch = rays_and_frame >> 16;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(dispatch * 0xCB1AB31Fu ^ 0x51E7u)));
  float3 sum = 0;
  for (uint i = 0; i < samples; ++i) {
    const float z = Random(state), phi = 2 * kPi * Random(state);
    const float r = sqrt(max(0.0, 1 - z * z));
    float3 direction = normalize(r * cos(phi) * s.tangent + r * sin(phi) * s.bitangent + z * s.normal);
    const float below = dot(direction, s.geometric);
    if (below < 0) direction -= 2 * below * s.geometric;
    sum += 2 * z * GatherRay(s.origin, s.bias, direction, GATHER_HITS, sky, state);
  }
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#elif PROBE_PIXEL

// The RR form of our ambient light ("Every effect as NVIDIA intends", docs/plan.md, stage 6; NVIDIA's Ray
// Reconstruction guide, docs/recon.md): each pixel's own rays a frame, rays_and_frame's low 16 bits of them, cosine-
// weighted round its shading normal (mirrored above the geometric surface) by white noise a pixel, frame and ray
// (surface_rays.hlsli, RayDirectionWhite), GATHER_HITS traced hits and the probes' cascades past them (GatherRay, as the
// screen probes' rays take it), no tile of pixels sharing them and no history: Ray Reconstruction denoises it. With
// cosine-weighted rays a ray's light is a sample of E / pi itself. B = PreExposure x their mean with our marker (the
// screen probes' composite clone: their rays see the occlusion, so no AO on it), or float4(E / pi, 1) added into Out
// (ACCUMULATE, the tests').
#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
[numthreads(8, 8, 1)] void PixelLight(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y || !ProbesWork()) return;  // the game's light stays
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;  // the sky
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) return;  // SampleGI's not valid here: left as it is
#endif
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const uint rays = max(rays_and_frame & 0xFFFFu, 1u), frame = rays_and_frame >> 16;
  float3 sum = 0;
  for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
    sum += GatherRay(s.origin, s.bias, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state);
  }
  const float3 irradiance = sum / rays;
#if ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000), 2);
#endif
}

#endif
