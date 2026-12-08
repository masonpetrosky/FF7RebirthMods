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
      uint p_state = Hash(p * 0x9E3779B9u ^ Hash(r * 0x85EBCA6Bu ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x51A7u)));
      const float3 lamps = LampsOverPiStochastic(hit, normal, bias, kStatic, pre, p_state, marked, true);
      if (marked) State.InterlockedOr(p * kStateBytes + 12, kLampMarked);  // ProbeState's flags (lamps build 4)
      float3 bounced = 0;
      if ((probe_flags & kOneBounce) == 0)
        ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, true, false, t);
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
  const float3 ray_origin = SafeRayOrigin(s);
  float3 sum = 0;
  for (uint i = 0; i < samples; ++i) {
    const float z = Random(state), phi = 2 * kPi * Random(state);
    const float r = sqrt(max(0.0, 1 - z * z));
    float3 direction = normalize(r * cos(phi) * s.tangent + r * sin(phi) * s.bitangent + z * s.normal);
    const float below = dot(direction, s.geometric);
    if (below < 0) direction -= 2 * below * s.geometric;
    sum += 2 * z * GatherRay(ray_origin, 0, direction, GATHER_HITS, sky, state);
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
// PIXEL_GUIDED (docs/plan.md, stage 6, "Rays guided by the last frame's rays"; pixel_guide.hlsli): each ray drawn
// from the cosine lobe (share kGuideCosine) or the pixel's tile's guide, its light L x the cosine density over the two
// strategies' mixed density (one-sample MIS, the balance heuristic: unbiased whatever the guide); without a guide the
// plain rays exactly. The first ray's direction and light kept for the next frame's guide (u9).
#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#if !PIXEL_GUIDED && !GATHER_TAG
#include "floor.hlsli"
// A detail pixel (session 58: a palm's leaflets, rivets' rims, a wall's bevelled corner glowed in game; with Ray
// Reconstruction off they did not: RR keeps a rare bright sample where no neighbour shares the pixel's orientation):
// a neighbour's shading normal off its own by more than `normal_cos` allows (0.8: ~37 degrees), or its depth more than
// 5% away (tested directly in reverse-Z without unprojecting neighbours).
bool DetailPixel(uint2 pixel, float device_z, float3 n, float3 to_camera, float normal_cos) {
  const int2 lo = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const int2 hi = lo + int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy) - 1;
  [unroll] for (uint k = 0; k < 4; ++k) {
    const int2 q = clamp(int2(pixel) + int2(k == 0 ? 1 : k == 1 ? -1 : 0, k == 2 ? 1 : k == 3 ? -1 : 0), lo, hi);
    const float z = Depth.Load(int3(q, 0));
    if (!(z > 0)) return true;  // beside the sky
    if (device_z - z > 0.05 * z) return true;  // foreground silhouette only (reverse-Z: don't outline flat background behind poles/characters)
    float3 m = normalize(GBufferA.Load(int3(q, 0)).xyz * 2 - 1);
    if (dot(m, to_camera) < 0) m = -m;
    if (dot(m, n) < normal_cos) return true;
  }
  return false;
}
#endif
#if PIXEL_GUIDED
#include "pixel_guide.hlsli"
void GuideRecord(uint2 offset, float3 direction, float luminance) {
  ScreenProbes.Store2(kGuideRecordsAt + (offset.y * GuideRect().x + offset.x) * 8,
                      uint2(PackDirection(direction), asuint(luminance)));
}
groupshared float g_guide_value[kGuideCells];    // the group's tile's cells (an 8 x 8 group lies in one tile)
groupshared float3 g_guide_centre[kGuideCells];  // their centres' directions
groupshared float g_guide_coarse[kGuideCoarse];  // the coarse cells' values (their four cells' sum)
groupshared float3 g_guide_coarse_centre[kGuideCoarse];
// A cell's weight for this pixel: its value x the pixel's cosine density at its centre; a coarse cell's likewise.
float GuideWeight(SurfaceRays s, uint k) { return g_guide_value[k] * CosineDensity(s, g_guide_centre[k]); }
float GuideCoarseWeight(SurfaceRays s, uint c) { return g_guide_coarse[c] * CosineDensity(s, g_guide_coarse_centre[c]); }
// The probability of cell k given its coarse cell (by the four cells' weights; alike where none has any).
float GuideFineShare(SurfaceRays s, uint k) {
  const uint c = GuideCoarseOf(k);
  float sum = 0;
  for (uint j = 0; j < 4; ++j) sum += GuideWeight(s, GuideFine(c, j));
  return sum > 0 ? GuideWeight(s, k) / sum : 0.25;
}
#endif
// What the camera sees at a pixel (DynamicSurfaceKind's: 0 the environment, 1 a prop, 2 a character); samples_pitch bit 7
// (tests, hair_kind=1; the hair sparkles of 2026-12-06): a hair pixel (G-buffer B's shading model) where our scene's
// camera ray finds nothing of ours taken as a character's.
uint PixelSurfaceKind(SurfaceRays s) {
  const uint kind = DynamicSurfaceKind(s.surface);
  return kind == 0 && s.hair ? 2u : kind;
}
[numthreads(8, 8, 1)] void PixelLight(uint3 id : SV_DispatchThreadID, uint t : SV_GroupIndex) {
#if PIXEL_GUIDED
  {
    const uint2 grid = GuideGrid();
    const uint2 at = min(id.xy / kGuideTile, grid - 1);
    const uint tile = at.y * grid.x + at.x;
    const bool fresh = GuideFresh();
    for (uint k = t; k < kGuideCells; k += 64) {
      const float v = fresh ? 0 : asfloat(ScreenProbes.Load(GuideValuesAt() + (tile * kGuideCells + k) * 4));
      g_guide_value[k] = v >= 0 && isfinite(v) ? v : 0;
      g_guide_centre[k] = GuideDirection((float2(k % kGuideSide, k / kGuideSide) + 0.5) / kGuideSide * 2 - 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (t < kGuideCoarse) {
      float v = 0;
      for (uint j = 0; j < 4; ++j) v += g_guide_value[GuideFine(t, j)];
      g_guide_coarse[t] = v;
      g_guide_coarse_centre[t] =
          GuideDirection((float2(t % kGuideCoarseSide, t / kGuideCoarseSide) + 0.5) / kGuideCoarseSide * 2 - 1);
    }
    GroupMemoryBarrierWithGroupSync();
  }
#endif
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  bool valid = id.x < rect_size.x && id.y < rect_size.y && ProbesWork();
  float device_z = 0;
  if (valid) {
    device_z = Depth.Load(int3(pixel, 0));
    valid = device_z > 0;  // not the sky
#if !ACCUMULATE
    valid = valid && EnvironmentIrradianceB[pixel].a != 0;  // SampleGI's not valid here: left as it is
#endif
  }
#if PIXEL_GUIDED || GATHER_TAG || ACCUMULATE
  if (!valid) {
#if PIXEL_GUIDED
    GuideRecord(id.xy, float3(0, 0, 1), -1);
#endif
    return;
  }
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  float reach = 0;
#if !PIXEL_GUIDED && !GATHER_TAG
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  float open = 0;
  uint channel = 0;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  uint shown = 0;
  if (character_rays > 0 || reach_code > 0 || floor_on) {
    const uint kind = PixelSurfaceKind(s);
    const bool character = characters_only ? kind == 2 : kind != 0;
    const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
    shown = character ? 1 : detail_on && DetailPixel(pixel, device_z, s.normal, to_camera, normal_cos) ? 2 : 0;
    if (shown != 0) {
      if (character_rays > 0) rays = character_rays;
      if (character && reach_code > 0) reach = 25.0 * float(1u << (reach_code - 1));
      if (character) channel = 1;
    }
  }
#endif
#else
  // Game form (NO_REACH=1): classify character & detail pixels and compact them into kPixelListAt for PixelLightExtra
  // (detail from the front, characters from the back) so pass 1 runs pure 1-ray environment warps and pass 2 runs pure
  // 2-ray detail warps and pure 4-ray character warps with zero mixed-ray divergence. rays_and_frame bit 7 (build 54):
  // the characters alone take the characters' form, a prop's pixels the environment's (its rays, its floor channel 0;
  // no fit sample, as its bake is the game's light on a movable thing): RR keeps the history of what stands still.
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  const bool split = (character_rays > 1 || reach_code > 0) && (samples_pitch & 2u) == 0;
  float open = 0;
  uint channel = 0;
  uint shown = 0;
  bool defer = false, prop = false;
  SurfaceRays s = (SurfaceRays)0;
  if (valid) {
    if ((diag & 48u) != 0) {
      const float4 bake = EnvironmentIrradianceB[pixel];
      EnvironmentIrradianceB[pixel] = float4((diag & 32u) != 0 ? float3(0, 0, 0) : bake.rgb, 2);
      valid = false;
    } else {
      s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
      if (character_rays > 0 || reach_code > 0 || floor_on) {
        const uint kind = PixelSurfaceKind(s);
        const bool character = characters_only ? kind == 2 : kind != 0;
        prop = characters_only && kind == 1;
        const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
        shown = character ? 1 : detail_on && DetailPixel(pixel, device_z, s.normal, to_camera, normal_cos) ? 2 : 0;
        if (character) channel = 1;
        if (split && shown != 0) defer = true;
      }
      if ((samples_pitch & 2u) != 0) {
        const float v = min(500.0 * shown * pre_exposure, 60000);
        EnvironmentIrradianceB[pixel] = float4(v, v, v, 2);
        valid = false;
      }
    }
  }
  if (split) {
    const bool defer_detail = defer && channel == 0;
    const bool defer_char = defer && channel != 0;
    const uint d_lanes = WaveActiveCountBits(defer_detail), d_before = WavePrefixCountBits(defer_detail);
    uint d_base = 0;
    if (WaveIsFirstLane() && d_lanes > 0) ScreenProbes.InterlockedAdd(kPixelListCountAt, d_lanes, d_base);
    d_base = WaveReadLaneFirst(d_base);
    // Bit 31: a prop's detail pixel (build 54), which gives the floor's fit no sample.
    if (defer_detail)
      ScreenProbes.Store(kPixelListAt + (d_base + d_before) * 4, id.x | (id.y << 15) | (prop ? 0x80000000u : 0u));
    const uint c_lanes = WaveActiveCountBits(defer_char), c_before = WavePrefixCountBits(defer_char);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) ScreenProbes.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (defer_char) {
      const uint max_pixels = rect_size.x * rect_size.y;
      ScreenProbes.Store(kPixelListAt + (max_pixels - 1u - (c_base + c_before)) * 4,
                         id.x | (id.y << 15) | (1u << 30));
    }
  }
  if (!valid || defer) return;
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float reach = 0;
#endif
#if PIXEL_GUIDED
  float total = 0;
  for (uint c = 0; c < kGuideCoarse; ++c) total += GuideCoarseWeight(s, c);
  const bool guide = total > 0 && isfinite(total);
#endif
  const float3 ray_origin = SafeRayOrigin(s);
  float3 sum = 0;
  bool met_dynamic = false;  // a first hop met a character or prop (the contact): no fit sample of the floor below
  for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
#if PIXEL_GUIDED
    // The strategy and the guide's cell and point by their own white noise (a pixel, frame and ray).
    const uint g = Hash(pixel.x * 0x9E3779B9u ^ Hash(pixel.y * 0x85EBCA6Bu ^ Hash(frame * 0xC2B2AE35u ^ Hash(i + 0x61DEu))));
    const uint g1 = Hash(g ^ 0x2545F491u), g2 = Hash(g1), g3 = Hash(g2);
    float3 direction;
    if (guide && float(g >> 8) * (1.0 / 16777216.0) >= kGuideCosine) {
      const float pick = float(g1 >> 8) * (1.0 / 16777216.0) * total;
      uint c = 0, last = 0;  // the first coarse cell whose running sum passes the pick (rounding short: the last with weight)
      float run = 0;
      for (; c < kGuideCoarse; ++c) {
        const float w = GuideCoarseWeight(s, c);
        if (w > 0) last = c;
        run += w;
        if (run > pick) break;
      }
      if (c >= kGuideCoarse) c = last;
      // Then one of its four by their weights (alike where none has any), by the pick's remainder.
      float w4[4], sum4 = 0;
      for (uint j = 0; j < 4; ++j) {
        w4[j] = GuideWeight(s, GuideFine(c, j));
        sum4 += w4[j];
      }
      const float pick4 = float(Hash(g3) >> 8) * (1.0 / 16777216.0);
      uint j4 = 0;
      if (sum4 > 0) {
        float run4 = w4[0] / sum4;
        while (j4 < 3 && run4 <= pick4) run4 += w4[++j4] / sum4;
      } else {
        j4 = min(uint(pick4 * 4), 3u);
      }
      const uint lo = GuideFine(c, j4);
      const float2 at = (float2(lo % kGuideSide, lo / kGuideSide) + float2(g2 >> 8, g3 >> 8) * (1.0 / 16777216.0)) /
                        kGuideSide;
      direction = GuideDirection(at * 2 - 1);
    } else {
      direction = RayDirectionWhite(s, pixel, frame, i);
    }
    const float rho = CosineDensity(s, direction);
    float pdf = rho;
    if (guide) {
      const uint k = GuideCell(direction);
      pdf = kGuideCosine * rho + (1 - kGuideCosine) * (GuideCoarseWeight(s, GuideCoarseOf(k)) / total) *
                                     GuideFineShare(s, k) * (kGuideCells / (4 * kPi));
    }
    const float3 light = rho > 0 ? GatherRay(ray_origin, 0, direction, GATHER_HITS, sky, state) : 0;
    sum += pdf > 0 ? light * (rho / pdf) : 0;
    if (i == 0) GuideRecord(id.xy, direction, rho > 0 ? dot(light, float3(0.2126, 0.7152, 0.0722)) : 0);
#elif GATHER_TAG
    sum += GatherRay(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, reach);
#else
    float first_t;
    float3 first_normal;
    // The first hop: the environment alone, or (details bit 26) the characters and props too, which then shade what
    // they stand on (their contact) and the floor's openness.
    sum += GatherRayAt(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, first_t,
                       first_normal, (samples_pitch & 0x4000000u) != 0 ? kStatic | kDynamic : kStatic, true, reach,
                       diag & 15u);
    open += first_t < 0 || first_t > kFloorOcclusion ? 1 : 0;
    met_dynamic = met_dynamic || g_first_dynamic;
#endif
  }
  float3 irradiance = sum / rays;
#if !PIXEL_GUIDED && !GATHER_TAG && !ACCUMULATE
  if (floor_on) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    // The fit, on a 4 x 4 stride turning a frame: the bake minus our light, and our openness, into the cell's sums;
    // not where a ray met a character or prop (build 49: the bake knows nothing of them, and their light or shade in
    // the fit went onto the cell's other pixels).
    const float4 bake = EnvironmentIrradianceB[pixel];
    uint cell_i;
    if (!met_dynamic && !prop && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u) && bake.a != 0 &&
        pre_exposure > 0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
      const float3 diff = clamp(bake.rgb / pre_exposure - irradiance, -kFloorClamp, kFloorClamp);
      if (all(isfinite(diff))) {
        const int3 q = int3(round(diff * kFloorScale));
        const uint at = FloorSumsAt(cell_i, channel);
        ScreenProbes.InterlockedAdd(at, asuint(q.x));
        ScreenProbes.InterlockedAdd(at + 4, asuint(q.y));
        ScreenProbes.InterlockedAdd(at + 8, asuint(q.z));
        ScreenProbes.InterlockedAdd(at + 12, 1u);
        ScreenProbes.InterlockedAdd(at + 16, uint(round(open / rays * 256)));
      }
    }
    irradiance += FloorAt(world, channel) * (open / rays);
  }
  if ((samples_pitch & 2u) != 0) irradiance = 500.0 * shown;
#endif
#if GATHER_TAG
  // The tests' tags (one ray): the light's luminance, the largest term's kind + 4 x its hit, its luminance, the lamp's
  // distance; written, not added.
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(float4(dot(irradiance, float3(0.2126, 0.7152, 0.0722)), float(g_tag_kind + 4 * g_tag_hop),
                               g_tag_value, g_tag_d)));
#elif ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000), 2);
#endif
}

#elif PROBE_PIXEL_BEGIN

#include "floor.hlsli"
[numthreads(1, 1, 1)] void PixelBegin() { ScreenProbes.Store4(kPixelListCountAt, uint4(0, 0, 0, 0)); }

#elif PROBE_PIXEL_EXTRA

#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#include "floor.hlsli"
// Compacted pass 2 of RR-form PixelLight: runs pure 2-ray detail warps (front of list) and pure 4-ray character warps
// (back of list) with zero mixed-ray divergence.
[numthreads(64, 1, 1)] void PixelLightExtra(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint max_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64 + lane;
  const uint2 counts = ScreenProbes.Load2(kPixelListCountAt);
  const uint detail_count = min(counts.x, max_pixels);
  const uint total = min(detail_count + counts.y, max_pixels);
  if (idx >= total) return;
  const uint slot = idx < detail_count ? idx : (max_pixels - 1u - (idx - detail_count));
  const uint packed = ScreenProbes.Load(kPixelListAt + slot * 4);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const uint channel = (packed >> 30) & 1u;
  const bool prop = (packed >> 31) != 0;  // a prop's detail pixel (build 54): no fit sample
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const uint frame = rays_and_frame >> 16;
  const uint character_rays = (rays_and_frame >> 8) & 15u, reach_code = (rays_and_frame >> 12) & 7u;
  const uint detail_rays = (samples_pitch >> 2) & 15u;
  const uint rays = channel == 0 && detail_rays > 0 ? detail_rays
                  : character_rays > 0              ? character_rays
                                                    : max(rays_and_frame & 0x7Fu, 1u);
  // Only moving characters (channel != 0, with their own floor channel 1) use reach=100 cm cascade far-field;
  // static detail pixels share the environment's reach=0 integrator and floor channel 0 so edges/rivets/poles never
  // pick up the cascades' +33-73% indoor bias or outline adjacent walls/floors.
  const float reach = channel != 0 && reach_code > 0 ? 25.0 * float(1u << (reach_code - 1)) : 0;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  // The open directions apart (build 41, session 74: the faces blotched in motion, where RR keeps little history): with
  // the reach, m = max(far_samples, rays) directions over the hemisphere (RayDirectionStratified's lattice), each
  // traced to its first hit within the reach and, open, the far field at its end (FarFieldAt; no cascade there: the ray
  // traced on) give the open directions' light; `rays` of them, evenly through the lattice, are the traced rays, which
  // give what they meet within the reach (their open first hops add nothing there, look nothing up, and answer for
  // their direction); the others only ask whether their direction is open (FirstHopOpen). The same expectation as the
  // rays alone (E[open x far] + E[met x near]), the far field's noise (its direction, which directions are open) over
  // the many directions. samples_pitch bits 22-25, 4 directions each (0: the rays alone, as before).
  const uint far_samples = ((samples_pitch >> 22) & 15u) * 4u;
  const bool far_average = far_samples > 0 && reach > 0 && reach < max_distance && (diag & 8u) == 0;
  const bool white = (samples_pitch & 0x40u) != 0;  // tests (rr_white=1): each direction its own white noise
  // Contact shading: the first hop within the reach meets the characters and props too (build 49: the characters'
  // pixels by details bit 27; the detail pixels, environment pixels, by the environment's bit 26, build 48), so an arm
  // by the body, a seated person's thighs, a rivet by a boot are shaded by what is near; past the reach the far field
  // stays the environment's.
  const bool contact = (samples_pitch & (channel != 0 ? 0x8000000u : 0x4000000u)) != 0;
  const uint first_mask = contact ? kStatic | kDynamic : kStatic;
  const float3 ray_origin = SafeRayOrigin(s);
  float3 irradiance = 0;
  float open = 0;
  // The bake's floor is fitted as if the characters and props were not there (the bake knows nothing of them) and
  // reaches the pixel through what is open with them (build 49: fitted with the contact's closures, it put the light
  // they took back onto the cell's open pixels, Kalm's characters 1.05x brighter at the median): fit_light and
  // fit_open, the pixel's light and openness without them, or no fit sample (fit_skip) where those are unknown.
  float3 fit_light = 0;
  float fit_open = 0;
  bool fit_skip = false;
  // The fit's samples: a 4 x 4 stride turning a frame.
  const bool fit_here = floor_on && !prop && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);
  if (far_average) {
    // Build 49 (the characters' contact: a body closes many of its own directions). The light is the open share times
    // the far field's mean over the open directions plus the closed share times what the closed ones meet, each part
    // estimated apart: n directions (details bits 28-31 over 4; 0: 2m) over the hemisphere (RayDirectionStratified's
    // lattice) ask whether they are open within the reach (any-hit rays, cheap beside the far field's exact lookups),
    // which gives both shares and the floor's openness (within the reach: kFloorOcclusion's 1 m at RrCharacterReach's
    // default); then up to m of the open ones look up the far field, and up to `rays` of the closed ones are traced for
    // what they meet, each picked systematically through its kind from a random start. The same expectation as build
    // 41's (m directions, a fixed `rays` of them traced), whose closed share came from whether those few met
    // something: with the contact, the light's noise on skin doubled.
    const uint m = min(max(far_samples, rays), 60u);
    // Bits 28-31: n / 4 (0: 2m), at most 60 (RayDirectionStratified's lattices).
    const uint n = min(max((samples_pitch >> 28) != 0 ? (samples_pitch >> 28) * 4u : 2 * m, m), 60u);
    uint4 closed_bits = 0, static_bits = 0;
    uint closed = 0, closed_static = 0;
    [loop] for (uint j = 0; j < n; ++j) {
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      // Closed, then (with the contact, at the floor's fit samples alone) whether the environment alone closes it too:
      // a second test only there (at every closed direction it cost 0.35 ms more on 8760).
      if (!FirstHopOpen(ray_origin, direction, reach, first_mask)) {
        closed_bits[j >> 5] |= 1u << (j & 31u);
        ++closed;
        if (!contact || (fit_here && !FirstHopOpen(ray_origin, direction, reach, kStatic))) {
          static_bits[j >> 5] |= 1u << (j & 31u);
          ++closed_static;
        }
      }
    }
    uint4 open_bits = ~closed_bits;
    [unroll] for (uint w = 0; w < 4; ++w)
      open_bits[w] &= n >= (w + 1) * 32 ? 0xFFFFFFFFu : n > w * 32 ? (1u << (n - w * 32)) - 1 : 0u;
    const uint opened = n - closed;
    uint pick_state = Hash(pixel.x * 0x6C8E9CF5u ^ Hash(pixel.y * 0x7FEB352Du ^ Hash(frame * 0x846CA68Bu)));
    float3 far_sum = 0;
    const uint looked = min(m, opened);
    const float far_start = looked < opened ? Random(pick_state) : 0;
    [loop] for (uint t = 0; t < looked; ++t) {
      const uint j = NthSetBit(open_bits, looked < opened ? min(uint((float(t) + far_start) * float(opened) / float(m)),
                                                                 opened - 1)
                                                          : t);
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      float3 far;
      if (!FarFieldAt(ray_origin, direction, reach, far)) {  // no cascade there: traced on, as GatherRayAt does
        uint state = Hash(pixel.x * 0x9E3779B9u ^ Hash(pixel.y * 0x85EBCA6Bu ^ Hash(frame * 0xC2B2AE35u ^ (j + 0xFA4Bu))));
        float first_t;
        float3 first_normal;
        far = GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, kStatic, true, 0,
                          diag & 15u);
      }
      far_sum += far;
    }
    float3 near_sum = 0, near_static_sum = 0;
    uint near_static = 0;
    const uint traced = min(rays, closed);
    const float near_start = traced < closed ? Random(pick_state) : 0;
    [loop] for (uint t = 0; t < traced; ++t) {
      const uint j = NthSetBit(closed_bits, traced < closed ? min(uint((float(t) + near_start) * float(closed) /
                                                                       float(rays)),
                                                                  closed - 1)
                                                            : t);
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(j ^ 0x7A11u))));
      float first_t;
      float3 first_normal;
      g_far_elsewhere = true;
      g_dynamic_ends = true;
      const float3 met = GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal,
                                     first_mask, true, reach, diag & 15u);
      g_far_elsewhere = false;
      g_dynamic_ends = false;
      near_sum += met;
      if ((static_bits[j >> 5] & (1u << (j & 31u))) != 0) {
        near_static_sum += met;
        ++near_static;
      }
    }
    const float3 far_mean = looked > 0 ? far_sum / float(looked) : 0;
    const float3 near_mean = traced > 0 ? near_sum / float(traced) : 0;
    irradiance = far_mean * (float(opened) / float(n)) + near_mean * (float(closed) / float(n));
    open = float(opened) / float(n) * float(rays);  // the floor's openness below is open / rays
    // Without the characters and props: the directions they close open (the far field's mean), the environment's
    // closed ones what the traced among them met (or all the traced, none of them the environment's); unknown where
    // they close some direction and no direction is open.
    fit_open = float(n - closed_static) / float(n);
    fit_light = far_mean * fit_open +
                (near_static > 0 ? near_static_sum / float(near_static) : near_mean) * (float(closed_static) / float(n));
    fit_skip = opened == 0 && closed > closed_static;
  } else {
    [loop] for (uint i = 0; i < rays; ++i) {
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
      float first_t;
      float3 first_normal;
      // The pixel's rays spread over the hemisphere (build 40, session 73: the faces' dots); samples_pitch's bit 6
      // (tests, rr_white=1): each its own white noise, as before.
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame, i) : RayDirectionStratified(s, pixel, frame, i, rays);
      irradiance += GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, first_mask,
                                true, reach, diag & 15u);
      open += first_t < 0 || first_t > kFloorOcclusion ? 1 : 0;
      fit_skip = fit_skip || g_first_dynamic;  // a ray met a character or prop: no fit sample (as PixelLight's)
    }
    irradiance /= rays;
    fit_light = irradiance;
    fit_open = open / rays;
  }
  if (floor_on) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float4 bake = EnvironmentIrradianceB[pixel];
    uint cell_i;
    if (fit_here && !fit_skip && bake.a != 0 && pre_exposure > 0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
      const float3 diff = clamp(bake.rgb / pre_exposure - fit_light, -kFloorClamp, kFloorClamp);
      if (all(isfinite(diff))) {
        const int3 q = int3(round(diff * kFloorScale));
        const uint at = FloorSumsAt(cell_i, channel);
        ScreenProbes.InterlockedAdd(at, asuint(q.x));
        ScreenProbes.InterlockedAdd(at + 4, asuint(q.y));
        ScreenProbes.InterlockedAdd(at + 8, asuint(q.z));
        ScreenProbes.InterlockedAdd(at + 12, 1u);
        ScreenProbes.InterlockedAdd(at + 16, uint(round(fit_open * 256)));
      }
    }
    irradiance += FloorAt(world, channel) * (open / rays);
  }
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000), 2);
}

#elif PROBE_FLOOR_UPDATE

// The bake's floor's cells (floor.hlsli), after the RR form's PixelLight added this frame's sums: a thread a cell; a
// cell the window now puts elsewhere taken afresh (none: rays_and_frame's bit 15 too), the sums' difference over their
// openness blended into its floor, the sums cleared.
#include "floor.hlsli"
[numthreads(64, 1, 1)] void FloorUpdate(uint3 id : SV_DispatchThreadID) {
  const uint i = id.x;
  if (i >= kFloorCells) return;
  const uint at = FloorCellAt(i);
  const int3 expected = FloorExpectedCell(i);
  const bool afresh = any(int3(ScreenProbes.Load3(at)) != expected) || (rays_and_frame & 0x8000u) != 0;
  if (afresh) ScreenProbes.Store3(at, asuint(expected));
  [unroll] for (uint channel = 0; channel < 2; ++channel) {
    const uint value = at + FloorValueAt(channel), sums = FloorSumsAt(i, channel);
    const uint4 s = ScreenProbes.Load4(sums);
    if (!afresh && s.w == 0) continue;
    float3 floor_rgb = 0;
    float weight = 0;
    if (!afresh) {
      const float4 v = asfloat(ScreenProbes.Load4(value));
      if (all(isfinite(v.xyz))) {
        floor_rgb = v.xyz;
        weight = v.w;
      }
    }
    const float open = float(ScreenProbes.Load(sums + 16)) / 256;  // the rays' openness summed over the pixels
    if (s.w > 0 && open > 0.05 * float(s.w)) {
      const float3 fit = float3(int3(s.xyz)) / (kFloorScale * open);
      // A cell seen by few pixels this frame moves less (its fit is noisier).
      const float take = (1 - kFloorKeep) * min(1.0, float(s.w) / kFloorFullCount);
      floor_rgb = weight > 0 ? lerp(floor_rgb, fit, take) : fit;
      weight = 1;
    }
    ScreenProbes.Store4(value, asuint(float4(floor_rgb, weight)));
    ScreenProbes.Store4(sums, uint4(0, 0, 0, 0));
    ScreenProbes.Store4(sums + 16, uint4(0, 0, 0, 0));
  }
}

#elif PROBE_GUIDE_BUILD

// The guides of the RR form's guided rays (pixel_guide.hlsli): a group a 16 x 16 tile, a thread a pixel's last ray;
// each of the tile's cells its rays' mean luminance blended into its kept value (kGuideKeep; a cell no ray met this
// frame fades by it). A fresh frame clears them: no guide; a frame our scene does not fit leaves them.
#include "pixel_guide.hlsli"
groupshared uint g_guide_cell[kGuideTile * kGuideTile];
groupshared float g_guide_light[kGuideTile * kGuideTile];
[numthreads(16, 16, 1)] void GuideBuild(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint t : SV_GroupIndex) {
  const uint2 grid = GuideGrid(), rect = GuideRect();
  if (any(group.xy >= grid)) return;  // the whole group
  const uint tile = group.y * grid.x + group.x;
  // Where our scene does not fit the view the rays did nothing: the guides stay as they are (build 62; cleared there
  // before, so the view came back from the pause menu unguided).
  if (!ProbesWork()) return;  // the whole dispatch
  const bool fresh = GuideFresh();
  const uint2 offset = group.xy * kGuideTile + local.xy;
  float light = -1;
  uint cell = 0;
  if (!fresh && all(offset < rect)) {
    const uint2 record = ScreenProbes.Load2(kGuideRecordsAt + (offset.y * rect.x + offset.x) * 8);
    light = asfloat(record.y);
    if (light >= 0 && isfinite(light)) cell = GuideCell(UnpackDirection(record.x));
    else light = -1;
  }
  g_guide_cell[t] = cell;
  g_guide_light[t] = light;
  GroupMemoryBarrierWithGroupSync();
  for (uint c = t; c < kGuideCells; c += kGuideTile * kGuideTile) {
    float sum = 0, n = 0;
    for (uint k = 0; k < kGuideTile * kGuideTile; ++k)
      if (g_guide_light[k] >= 0 && g_guide_cell[k] == c) {
        sum += g_guide_light[k];
        n += 1;
      }
    const uint at = GuideValuesAt() + (tile * kGuideCells + c) * 4;
    const float last = fresh ? 0 : asfloat(ScreenProbes.Load(at));
    float value = n > 0 ? lerp(sum / n, last, kGuideKeep) : last * kGuideKeep;
    if (!(value >= 0 && isfinite(value))) value = 0;
    ScreenProbes.Store(at, asuint(value));
  }
}

#elif PROBE_RESTIR_INITIAL || PROBE_RESTIR_SHADE || PROBE_RESTIR_REMEMBER

// ReSTIR GI for the RR form's ambient light (docs/plan.md, stage 6, "ReSTIR GI for the RR form"; NVIDIA's RTXDI SDK's
// method, third_party/rtxdi_docs: RestirGI.md, ShaderAPI-RestirGI.md, NoiseAndBias.md). Each pixel's ray (as
// PixelLight's: cosine-weighted, white noise, GATHER_HITS traced hits and the cascades past them) gives a secondary
// surface: its point y, its normal, the light leaving it toward the pixel (taken as Lambertian, as RTXDI takes it). A
// reservoir a pixel keeps one such sample with its weight W (an inverse pdf) and the count M of samples behind it:
//   RestirInitial (8, 8): this frame's sample into a reservoir (M 1), then (temporal reuse) the last frame's reservoir
//       at the surface reprojected by the last view, its position permuted each frame (the RR guide's "randomize the
//       temporal reuse step"), where its distance and normal agree, its M capped, reconnected from the surface it was
//       kept at (the pixel the permutation moved to, as this frame holds it: the Jacobian, without which the permuted
//       history read 3 points dark) and normalized as RTXDI's temporal resampling does (pi / piSum, the history's
//       target at its own surface, 0 where its surface does not see this pixel's own sample, a ray when the
//       permutation moved it: without it the permuted history counted where it could not have produced the sample and
//       read 3 points dark; 1/M let a sample grazing at the permuted pixel, W ~ 1/cos there, shine at full weight
//       here, 1e5 in a pixel); written as this frame's.
//   RestirShade (8, 8): (spatial reuse) up to `spatial` neighbours' reservoirs of this frame, within kSpatialRadius on
//       the same surface, each reconnected to this pixel (the Jacobian of the solid angle, a visibility ray), combined
//       and normalized by RTXDI's ray-traced bias correction (RTXDI_GISpatialResampling: pi / piSum, piSum the sum over
//       the reservoirs taken of the selected sample's target at their surface (0 where it is not seen from there) x
//       their M, pi its target at the surface it came from; 1/M darkened the room 10 points, and 1/Z (the M of the
//       surfaces that see it) ran away when the surface it came from failed its own visibility ray: Z fell to this
//       pixel's M and W rose by the neighbour's, hop after hop, to 1e20 within 600 frames, the halos round the lamps
//       in game, session 52);
//       then the shading, E / pi = the sample's light x cos / pi x W, into B with our marker (or Out, the tests'). Its
//       reservoir is kept (array 1) and is what the next frame's temporal reuse takes (RTXDI's spatiotemporal reuse:
//       not fed back, the spatial step added the neighbours' noise without lowering a pixel's own, 2026-11-27).
//   RestirRemember (1): this frame's view kept, the reservoirs' parity turned.
// rays_and_frame's low 16 bits: the spatial samples (bits 0-3), the temporal M cap (bits 4-9; 0: no temporal reuse),
// no history this frame (bit 10), no permutation (bit 11); the frame in the high bits. The u9 buffer (ours): 16 bytes,
// the last view (RememberView's, 128 bytes) at 16, then two arrays of 32-byte reservoirs a pixel of the view rect: 0
// this frame's after the temporal reuse, 1 this frame's after the spatial reuse (the next frame's history).
#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
static const uint kRestirViewAt = 16, kRestirAt = 144;
static const float kSpatialRadius = 32;  // pixels
static const float kSkyDistance = 1e6;   // cm: a ray that met the sky, its sample that far along it

uint RestirSpatial() { return rays_and_frame & 15u; }
uint RestirMCap() { return (rays_and_frame >> 4) & 63u; }
bool RestirFresh() { return (rays_and_frame & 0x400u) != 0; }
bool RestirPermute() { return (rays_and_frame & 0x800u) == 0; }
uint RestirFrame() { return rays_and_frame >> 16; }
uint2 RestirRect() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
static const uint kTemporal = 0, kSpatial = 1;  // the reservoirs' arrays
uint RestirAt(uint array, uint2 offset) {
  const uint2 rect = RestirRect();
  return kRestirAt + (array * rect.x * rect.y + offset.y * rect.x + offset.x) * 32;
}

struct Reservoir {
  float3 y;         // the sample's point (world, cm)
  float3 ny;        // its normal
  float3 light;     // the light leaving it toward the pixel
  float M, W;       // the samples behind it; its weight (an inverse pdf)
  float w_sum;      // while streaming
  float distance;   // the pixel's surface: its distance from the camera (cm; 0 or less: none) and normal
  float3 n;
};

Reservoir EmptyReservoir() {
  Reservoir r = (Reservoir)0;
  r.ny = float3(0, 0, 1);
  r.n = float3(0, 0, 1);
  return r;
}

uint4x2 PackReservoir(Reservoir r) {
  const uint2 nq = uint2(saturate(OctFromDirection(r.n) * 0.5 + 0.5) * 255 + 0.5);
  uint4x2 p;
  p[0] = uint2(asuint(r.y.x), asuint(r.y.y));
  p[1] = uint2(asuint(r.y.z), PackDirection(r.ny));
  p[2] = uint2(f32tof16(r.light.r) | (f32tof16(r.light.g) << 16), f32tof16(r.light.b) | (f32tof16(min(r.M, 60000)) << 16));
  p[3] = uint2(asuint(r.W), f32tof16(r.distance / 100) | (nq.x << 16) | (nq.y << 24));
  return p;
}

Reservoir LoadReservoir(uint at) {
  const uint4 a = ScreenProbes.Load4(at), b = ScreenProbes.Load4(at + 16);
  Reservoir r;
  r.y = float3(asfloat(a.x), asfloat(a.y), asfloat(a.z));
  r.ny = DirectionFromOct(float2(a.w & 0xFFFFu, a.w >> 16) / 65535 * 2 - 1);
  r.light = float3(f16tof32(b.x), f16tof32(b.x >> 16), f16tof32(b.y));
  r.M = f16tof32(b.y >> 16);
  r.W = asfloat(b.z);
  r.w_sum = 0;
  r.distance = f16tof32(b.w) * 100;
  r.n = DirectionFromOct(float2((b.w >> 16) & 255u, b.w >> 24) / 255 * 2 - 1);
  if (!all(isfinite(r.light)) || !isfinite(r.W)) r.M = 0;
  return r;
}

void StoreReservoir(uint at, Reservoir r) {
  const uint4x2 p = PackReservoir(r);
  ScreenProbes.Store4(at, uint4(p[0], p[1]));
  ScreenProbes.Store4(at + 16, uint4(p[2], p[3]));
}

// The target at a receiving point x (world) with normal n: the sample's light's luminance x the cosine toward it.
float RestirTarget(Reservoir s, float3 x, float3 n) {
  const float3 to = s.y - x;
  const float d = length(to);
  return d > 0 ? Luminance(s.light) * max(0.0, dot(n, to / d)) : 0;
}

// Streams reservoir `s` (its sample's target here `target`, its weight W and count M) into `r`; true when its sample
// is selected.
bool RestirCombine(inout Reservoir r, Reservoir s, float target, float jacobian, inout uint state) {
  const float w = target * s.W * s.M * jacobian;
  r.w_sum += w;
  r.M += s.M;
  if (w > 0 && Random(state) * r.w_sum < w) {
    r.y = s.y;
    r.ny = s.ny;
    r.light = s.light;
    return true;
  }
  return false;
}

#if PROBE_RESTIR_INITIAL

[numthreads(8, 8, 1)] void RestirInitial(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RestirRect();
  if (any(id.xy >= rect)) return;
  const uint write_at = RestirAt(kTemporal, id.xy);
  if (!ProbesWork()) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) {  // the sky: no surface
    StoreReservoir(write_at, EmptyReservoir());
    return;
  }
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 x = s.surface - pre;  // world
  const uint frame = RestirFrame();
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E57u)));
  // This frame's sample: PixelLight's ray.
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 direction = RayDirectionWhite(s, pixel, frame, 0);
  float first_t;
  float3 first_normal;
  const float3 light =
      GatherRayAt(ray_origin, 0, direction, GATHER_HITS, asfloat(SkyLevelIn.Load3(0)), state, first_t, first_normal);
  Reservoir r = EmptyReservoir();
  r.distance = s.distance;
  r.n = s.normal;
  Reservoir mine = r;
  mine.y = first_t >= 0 ? ray_origin + direction * first_t - pre : x + direction * kSkyDistance;
  mine.ny = first_t >= 0 ? first_normal : -direction;
  mine.light = light;
  mine.M = 1;
  // Its source pdf is cos / pi (cosine-weighted), so its weight target / pdf; as a reservoir of one, W = 1 / pdf.
  const float cos_theta = max(dot(s.normal, direction), 1e-4);
  mine.W = kPi / cos_theta;
  RestirCombine(r, mine, RestirTarget(mine, x, s.normal), 1, state);
  bool took_last = false, had_last = false;
  Reservoir last = EmptyReservoir();
  float3 x_last = x, origin_last = s.origin;
  float bias_last = s.bias;
  bool moved = false;  // the history kept at another surface (the permutation's)
  // Temporal reuse: the last frame's reservoir at this surface, its pixel permuted.
  float2 f;
  float expected;
  uint parity;
  const uint cap = RestirMCap();
  if (cap > 0 && !RestirFresh() && LastViewPixel(kRestirViewAt, x, f, expected, parity)) {
    const int2 q0 = int2(round(f));
    int2 q = q0;
    if (RestirPermute()) {
      const uint p = Hash(frame * 0x2C1B3C6Du ^ 0x51u) & 3u;  // the same offset for the whole frame: a permutation
      const int2 permuted = q0 ^ int2(p & 1u, p >> 1);
      // The surface the history was kept at: this pixel's neighbour by the permutation's offset, as this frame holds
      // it. Permuted only where that is this pixel's surface (its normal within ~25 degrees, on this pixel's plane):
      // across the edges of fine geometry (railings, leaves, the stairs) the neighbour's history and visibility are
      // another surface's, and the permuted light read 11 points bright there (RTXDI tests its permuted temporal
      // neighbour's surface the same way).
      const int2 src_offset = int2(id.xy) + (permuted - q0);
      if (any(permuted != q0) && all(src_offset >= 0) && all(src_offset < int2(rect))) {
        const int2 src_pixel = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + src_offset;
        const float src_z = Depth.Load(int3(src_pixel, 0));
        if (src_z > 0) {
          const SurfaceRays sl = SurfaceRaysAt(uint2(src_pixel), src_z, normal_bias, normal_scale);
          if (dot(sl.normal, s.normal) > 0.9 && abs(dot(sl.surface - s.surface, s.normal)) < 0.01 * s.distance) {
            q = permuted;
            x_last = sl.surface - pre;
            origin_last = sl.origin;
            bias_last = sl.bias;
            moved = true;
          }
        }
      }
    }
    if (all(q >= 0) && all(q < int2(rect))) {
      last = LoadReservoir(RestirAt(kSpatial, uint2(q)));
      if (last.M > 0 && HistoryAgrees(last.distance, expected, last.n, s.normal)) {
        // The Jacobian of the solid angle from the history's surface to this one (as the spatial step's).
        const float3 to_p = x - last.y, to_q = x_last - last.y;
        const float dp2 = dot(to_p, to_p), dq2 = dot(to_q, to_q);
        const float cos_p = abs(dot(last.ny, to_p * rsqrt(max(dp2, 1e-8)))),
                    cos_q = abs(dot(last.ny, to_q * rsqrt(max(dq2, 1e-8))));
        const float jacobian = cos_q > 1e-4 && dp2 > 0 ? (cos_p / cos_q) * (dq2 / dp2) : 0;
        if (jacobian > 0.1 && jacobian < 10) {
          last.M = min(last.M, float(cap));
          took_last = RestirCombine(r, last, RestirTarget(last, x, s.normal), jacobian, state);
          had_last = true;
        }
      }
    }
  }
  // RTXDI's normalization: piSum the selected sample's target at each surface x its M (this pixel's sample M 1; the
  // history's at its surface, here with its own normal), pi the target at the surface it came from.
  float target = RestirTarget(r, x, s.normal);
  if (target > 0 && took_last && moved) {  // the permuted history's sample seen from here? (else nothing of it here)
    RayDesc ray;
    ray.Origin = s.origin;
    const float3 to = r.y + pre - s.origin;
    const float d = length(to);
    ray.Direction = to / max(d, 1e-4);
    ray.TMin = s.bias;
    ray.TMax = max(d - 2 * s.bias, 0.0);
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, ray, kStatic);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) target = 0;
  }
  float pi = target, pi_sum = target * mine.M;
  if (had_last) {
    float ps = RestirTarget(r, x_last, last.n);
    if (ps > 0 && moved && !took_last) {  // this pixel's sample seen from the history's surface? (its own: by its rays)
      RayDesc ray;
      ray.Origin = origin_last;
      const float3 to = r.y + pre - origin_last;
      const float d = length(to);
      ray.Direction = to / max(d, 1e-4);
      ray.TMin = bias_last;
      ray.TMax = max(d - 2 * bias_last, 0.0);
      RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
      TraceScene(query, ray, kStatic);
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ps = 0;
    }
    pi_sum += ps * last.M;
    if (took_last) pi = ps;
  }
  r.W = target > 0 && pi_sum > 0 ? r.w_sum * pi / (pi_sum * target) : 0;
  StoreReservoir(write_at, r);
}

#elif PROBE_RESTIR_SHADE

[numthreads(8, 8, 1)] void RestirShade(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RestirRect();
  if (any(id.xy >= rect) || !ProbesWork()) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) {  // the sky: no history here for the next frame
    StoreReservoir(RestirAt(kSpatial, id.xy), EmptyReservoir());
    return;
  }
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 x = s.surface - pre;
  const uint parity = kTemporal;
  Reservoir mine = LoadReservoir(RestirAt(parity, id.xy));
  Reservoir r = EmptyReservoir();
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(RestirFrame() * 0xCB1AB31Fu ^ 0x5A7Eu)));
  if (mine.M > 0) RestirCombine(r, mine, RestirTarget(mine, x, s.normal), 1, state);
  // The reservoirs taken (their surfaces and M), for the normalization: this pixel's first.
  static const uint kMaxTaken = 9;
  float3 taken_x[kMaxTaken], taken_n[kMaxTaken], taken_origin[kMaxTaken];
  float taken_m[kMaxTaken], taken_bias[kMaxTaken];
  uint taken = 0;
  taken_x[0] = x;
  taken_n[0] = s.normal;
  taken_origin[0] = s.origin;
  taken_bias[0] = s.bias;
  taken_m[0] = mine.M;
  taken = 1;
  uint selected = 0;  // the reservoir taken whose sample was selected
  // Spatial reuse: neighbours on the same surface, more where this pixel's history is short (RTXDI's disocclusion boost).
  const uint spatial = min(RestirSpatial() * (mine.M < 4 ? 2 : 1), kMaxTaken - 1);
  [loop] for (uint k = 0; k < spatial; ++k) {
    const float radius = kSpatialRadius * sqrt(Random(state)), angle = 6.2831853 * Random(state);
    const int2 q = int2(id.xy) + int2(round(radius * float2(cos(angle), sin(angle))));
    if (any(q < 0) || any(q >= int2(rect)) || all(q == int2(id.xy))) continue;
    Reservoir n = LoadReservoir(RestirAt(parity, uint2(q)));
    if (!(n.M > 0) || !HistoryAgrees(n.distance, s.distance, n.n, s.normal)) continue;
    // The neighbour's surface as it builds its own (its point, normal, the start of its rays): its visibility ray to
    // its own sample must not fail where its rays found it.
    const uint2 q_pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(q);
    const float q_z = Depth.Load(int3(q_pixel, 0));
    if (!(q_z > 0)) continue;
    const SurfaceRays sq = SurfaceRaysAt(q_pixel, q_z, normal_bias, normal_scale);
    const float3 xq = sq.surface - pre;
    // The Jacobian of the solid angle from the neighbour's point to this one (the sample's cosine and distance).
    const float3 to_p = x - n.y, to_q = xq - n.y;
    const float dp2 = dot(to_p, to_p), dq2 = dot(to_q, to_q);
    const float cos_p = abs(dot(n.ny, to_p * rsqrt(max(dp2, 1e-8)))), cos_q = abs(dot(n.ny, to_q * rsqrt(max(dq2, 1e-8))));
    float jacobian = cos_q > 1e-4 && dp2 > 0 ? (cos_p / cos_q) * (dq2 / dp2) : 0;
    if (!(jacobian > 0.1 && jacobian < 10)) continue;  // RTXDI's guard against reconnections far off
    float target = RestirTarget(n, x, s.normal);
    if (target > 0) {  // the reconnection seen from here (RTXDI's ray-traced bias correction)
      RayDesc ray;
      ray.Origin = s.origin;
      const float3 to = n.y + pre - s.origin;
      const float d = length(to);
      ray.Direction = to / d;
      ray.TMin = s.bias;
      ray.TMax = max(d - 2 * s.bias, 0.0);
      RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
      TraceScene(query, ray, kStatic);
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) target = 0;
    }
    if (RestirCombine(r, n, target, jacobian, state)) selected = taken;
    taken_x[taken] = xq;
    taken_n[taken] = sq.normal;
    taken_origin[taken] = sq.origin;
    taken_bias[taken] = sq.bias;
    taken_m[taken] = n.M;
    ++taken;
  }
  // RTXDI's ray-traced bias correction: piSum the selected sample's target at each reservoir's surface (0 where it is
  // not seen from there) x its M; pi the target at the surface it came from (this pixel's own: its target here, its
  // visibility traced above).
  float pi = 0, pi_sum = 0;
  [loop] for (uint t = 0; t < taken; ++t) {
    float ps = RestirTarget(r, taken_x[t], taken_n[t]);
    if (!(taken_m[t] > 0) || !(ps > 0)) continue;
    if (t > 0) {
      RayDesc ray;
      ray.Origin = taken_origin[t];
      const float3 to = r.y + pre - taken_origin[t];
      const float d = length(to);
      ray.Direction = to / max(d, 1e-4);
      ray.TMin = taken_bias[t];
      ray.TMax = max(d - 2 * taken_bias[t], 0.0);
      RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
      TraceScene(query, ray, kStatic);
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ps = 0;
    }
    pi_sum += ps * taken_m[t];
    if (t == selected) pi = ps;
  }
  {
    const float target = RestirTarget(r, x, s.normal);
    r.W = target > 0 && pi_sum > 0 ? r.w_sum * pi / (pi_sum * target) : 0;
  }
  r.distance = s.distance;
  r.n = s.normal;
  StoreReservoir(RestirAt(kSpatial, id.xy), r);  // the next frame's history
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) return;  // SampleGI's not valid here: left as it is
#endif
  // The shading: E / pi of the selected sample, Lambert at this pixel.
  const float3 to = r.y - x;
  const float d = length(to);
  const float3 irradiance = d > 0 && r.W > 0 ? r.light * max(0.0, dot(s.normal, to / d)) / kPi * r.W : 0;
#if ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000), 2);
#endif
}

#else  // PROBE_RESTIR_REMEMBER

[numthreads(1, 1, 1)] void RestirRemember() { RememberView(kRestirViewAt, ProbesWork()); }

#endif

#elif BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST || BOUNCE_UPDATE || BOUNCE_EMISSIVE

// The bounce cache's passes (bounce_cache.hlsli; probes.cpp, RecordBounceCache / RecordBounceEmissive).
#if BOUNCE_CLEAR

// Every slot free and its light + emissive 0 (the buffer's first use).
[numthreads(64, 1, 1)] void BounceClear(uint id : SV_DispatchThreadID) {
  if (id >= kBounceSlots) return;
  State.Store(kBounceKeysAt + id * 4, 0);
  State.Store(kBounceAskedAt + id * 4, 0);
  State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
  State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
  State.Store2(kBounceEmissiveAt + id * 8, uint2(0, 0));
  if (id == 0) State.Store4(kBounceCountAt, uint4(0, 0, 0, 0));
}

#elif BOUNCE_BEGIN

// The list's count cleared; the cache's clock on by a frame where our scene fits the view (build 62: in the pause menu
// it stands still, so no cell ages there).
[numthreads(1, 1, 1)] void BounceBegin() {
  State.Store(kBounceCountAt, 0);
  if (ProbesWork()) State.Store(kBounceClockAt, State.Load(kBounceClockAt) + 1);
}

#elif BOUNCE_LIST

// Each slot: freed (with its light) when no ray asked for it in kBounceKeepFrames of the cache's clock; else its last
// update taken as its light and the slot listed for this frame's. Where our scene does not fit the view, nothing
// (build 62: an update's rays would meet what the game shows there, the pause menu's stage; build 61's rule, the game's
// frame count, kept for the tests, ran it there too).
[numthreads(64, 1, 1)] void BounceList(uint id : SV_DispatchThreadID) {
  bool live = false;
  const bool work = ProbesWork() || (bounce_flags & kBounceAgeByFrame) != 0;
  if (work && id < kBounceSlots && State.Load(kBounceKeysAt + id * 4) != 0) {
    if (((BounceClock() - State.Load(kBounceAskedAt + id * 4)) & 0xFFFFu) > kBounceKeepFrames) {
      State.Store(kBounceKeysAt + id * 4, 0);
      State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
      State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
      State.Store2(kBounceEmissiveAt + id * 8, uint2(0, 0));
    } else {
      State.Store2(kBounceLightAt + id * 8, State.Load2(kBounceNextAt + id * 8));
      live = true;
    }
  }
  const uint lanes = WaveActiveCountBits(live), before = WavePrefixCountBits(live);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) State.InterlockedAdd(kBounceCountAt, lanes, base);
  base = WaveReadLaneFirst(base);
  if (live) State.Store(kBounceListAt + (base + before) * 4, id);
}

#elif BOUNCE_UPDATE

// A listed cell's ray: from its point over its normal's hemisphere by the cosine, one traced hit with the sun, the
// lamps and the cache's light there (this frame's lookups read the light BounceList took, never what this pass
// writes); its light at that hit is an estimate of the cell's light (the cosine-weighted mean radiance arriving:
// irradiance over pi, the cascades' `bounced`), mixed into the cell's next light.
[numthreads(64, 1, 1)] void BounceUpdate(uint id : SV_DispatchThreadID) {
  if (id >= State.Load(kBounceCountAt) || Fit.Load(0) != 0) return;
  const uint slot = State.Load(kBounceListAt + id * 4);
  const uint4 p = State.Load4(kBouncePointsAt + slot * 16);
  const float3 normal = BounceUnoct(p.w);
  const float3 at = asfloat(p.xyz) + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float bias = normal_bias + normal_scale * length(at - camera);
  uint state = Hash(slot * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0xB0C3u));
  const float u = Random(state), v = 2 * kPi * Random(state);
  float3 t, b;
  Basis(normal, t, b);
  const float3 direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal);
  float first_t;
  float3 first_normal;
  // Clamp the cell's ray origin short of any opposing wall within `bias` so cells on the back of pipes/trim facing a
  // thin exterior bulkhead never start their bounce ray on the exterior side of the wall.
  float3 bounce_origin = at + normal * bias;
  {
    const float start_off = min(0.05, 0.25 * bias);
    const float span = max(0.0, bias - start_off);
    if (span > 1e-3) {
      RayDesc qray;
      qray.Origin = at + normal * start_off;
      qray.Direction = normal;
      qray.TMin = 0;
      qray.TMax = span;
      RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
      q.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
      q.Proceed();
      if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        bounce_origin = qray.Origin + normal * (0.5 * q.CommittedRayT());
    }
  }
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  // Direct incoming irradiance (sun + lamps, / pi) at this cell's thin-wall-safe surface origin, plus multi-bounce
  // irradiance arriving over the cosine hemisphere (reading SHaRC at its hit -> full infinite-bounce rendering eq.).
  float3 direct = 0;
  const float sun_facing = dot(normal, to_sun);
  if (sun_facing > 0 && any(sun_color > 0) && SunSeen(bounce_origin, normal, 0.0, kStatic))
    direct += sun_color * (sun_facing / kPi);
  direct += LampsOverPiStochastic(bounce_origin, normal, 0.0, kStatic, pre, state);
  const float3 bounced = (probe_flags & kOneBounce) == 0
                             ? GatherRayAt(bounce_origin, 0, direction, 1, asfloat(SkyLevelIn.Load3(0)), state, first_t,
                                           first_normal, kStatic, true, 0.0, 0u, false, 150.0)
                             : 0;
  const float3 estimate = direct + bounced;
  const float4 before = BounceUnpack(State.Load2(kBounceLightAt + slot * 8));
  const float n = min(max(before.w, 0) + 1, kBounceMaxSamples);
  const float3 light = clamp(lerp(before.rgb, estimate, 1 / n), 0, 60000);
  State.Store2(kBounceNextAt + slot * 8, BouncePack(float4(all(isfinite(light)) ? light : before.rgb, n)));
}

#elif BOUNCE_EMISSIVE

// Phase 2: zero-cost screen-to-world emissive GI injection. Runs at quarter resolution (rotating 4x4 sub-pixel each
// frame) right before DirectLightPT when EnvironmentIrradianceB (bound to OutTextureColor UAV) holds pure base-pass
// emissive. Splats static glowing surfaces (neon signs, floor puck lights, Mako, bar signs, lanterns) directly into
// SHaRC's kBounceEmissiveAt, and decays dark pixels on existing emissive cells for energy-conserving area averaging
// and instant turn-off response while keeping off-screen/behind-camera neon alive in the cache.
[numthreads(8, 8, 1)] void BounceInjectEmissive(uint3 id : SV_DispatchThreadID) {
  if (!ProbesWork() || !BounceCacheOn() || !(pre_exposure > 0.0)) return;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint f = BounceFrame();
  const uint2 coord = id.xy * 4u + uint2(f & 3u, (f >> 2) & 3u);
  if (coord.x >= rect_size.x || coord.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + coord;
  uint sc_w, sc_h;
  EnvironmentIrradianceB.GetDimensions(sc_w, sc_h);
  if (pixel.x >= sc_w || pixel.y >= sc_h) return;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0.0)) return;
  // Skip moving characters/weapons when Velocity is bound so moving Materia/glow never stamps trails into the world.
  if ((rays_and_frame & 1u) != 0 && Velocity.Load(int3(pixel, 0)).x != 0.0) return;
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;
  if (model == kHair) return;
  const float3 raw = EnvironmentIrradianceB[pixel].rgb;
  if (!all(isfinite(raw))) return;
  float3 em = max(raw, 0.0) / pre_exposure;
  const float em_lum = dot(em, float3(0.2126, 0.7152, 0.0722));

  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 cam = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 world = surface - pre;
  const float3 to_cam = cam - surface;
  const float dist = length(to_cam);
  const float3 to_cam_dir = to_cam / max(dist, 1e-3);
  const float3 n_raw = GBufferA.Load(int3(pixel, 0)).xyz * 2.0 - 1.0;
  float3 normal;
  if (model == 0u || dot(n_raw, n_raw) < 0.04) {
    // Unlit neon signs, Mako pools, and LED strips have no lit GBufferA normal: reconstruct from depth.
    normal = GeometricNormal(int2(pixel), device_z, surface, to_cam_dir, to_cam);
  } else {
    normal = normalize(n_raw);
    if (dot(normal, to_cam) < 0.0) normal = -normal;
  }
  uint bucket;
  const uint key = BounceKey(world, normal, dist, float2(0.5, 0.5), bucket);

  const uint cur_tag = 0x8000u | (f & 0x7FFFu);
  if (em_lum > 0.15) {
    // Skip standing-still dynamic characters/props (only ~0.2-0.4% of pixels reach here); their emissive is already
    // tracked per-section by SampleEmissiveUavCS so glowing Materia/weapons never stamp ghost glow into static world cells.
    if (DynamicSurfaceKind(surface) != 0u) return;
    if (em_lum > 400.0) em *= 400.0 / em_lum;
    bool found;
    const uint slot = BounceSlot(bucket, key, world, normal, found);
    if (slot == ~0u) return;
    const uint clock = BounceClock();
    if (State.Load(kBounceAskedAt + slot * 4) != clock) State.Store(kBounceAskedAt + slot * 4, clock);
    const uint2 prev_raw = State.Load2(kBounceEmissiveAt + slot * 8);
    const uint prev_tag = prev_raw.y >> 16;
    const float3 prev_rgb = prev_tag != 0u ? float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y)) : 0;
    // Same-frame peak avoids diluting thin 2 cm neon strips/bar lights inside 8-30 cm cells; across frames blend smoothly.
    const float3 next_em = prev_tag == 0u ? em : (prev_tag == cur_tag ? max(prev_rgb, em) : lerp(prev_rgb, em, 0.35));
    State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(all(isfinite(next_em)) ? next_em : prev_rgb, cur_tag));
  } else {
    // Non-emissive pixel: lookup-only (never claim new slots). Only decay a cell after 4+ frames without any emissive hit
    // so dark border pixels beside thin neon tubes / floor pucks never dilute them, while shut-off lights fade cleanly.
    const uint first = bucket * kBounceWays;
    const uint4 a = State.Load4(kBounceKeysAt + first * 4), b = State.Load4(kBounceKeysAt + first * 4 + 16);
    uint slot = ~0u;
    [unroll] for (uint i = 0; i < 4; ++i) {
      if (a[i] == key) slot = first + i;
      if (b[i] == key) slot = first + 4 + i;
    }
    if (slot == ~0u) return;
    const uint2 prev_raw = State.Load2(kBounceEmissiveAt + slot * 8);
    const uint prev_tag = prev_raw.y >> 16;
    if (prev_tag == 0u) return;
    const uint age = (f - (prev_tag & 0x7FFFu)) & 0x7FFFu;
    if (age < 4u || age >= 0x4000u) return;
    const float3 prev_rgb = float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y));
    const float3 next_em = prev_rgb * 0.75;
    if (dot(next_em, float3(0.2126, 0.7152, 0.0722)) < 0.05) {
      State.Store2(kBounceEmissiveAt + slot * 8, uint2(0, 0));
    } else {
      State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(next_em, prev_tag));
    }
  }
}

#endif

#elif PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC_SATIN || PATH_INDIRECT_SPEC_MIRROR || PATH_INDIRECT_CHAR

#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
#include "floor.hlsli"
#include "game_surface.hlsli"

// Calibrated bake-floor gains (deeper path-traced shadow contrast & richer multi-bounce color bleed on environment while
// keeping NPC/party faces naturally sculpted and auto-exposure anchored).
static const float kEnvFloorGain = 0.40;
static const float kCharFloorGain = 0.70;
// Software-SER roughness split: >= 0.12 uses the ultra-lean SHaRC-only specular pass (2 TraceRayInline sites, 0 lamp
// loops); < 0.12 (true razor-sharp mirrors) runs compacted exact direct sun+lamps+2nd-bounce.
static const float kMirrorRoughCut = 0.12;

#if !PATH_INDIRECT_BASE
// Heitz 2018 GGX visible-normal sampling (matches path_trace.hlsli / reflections.hlsl).
float3 PathSampleGgxVndf(float3 v, float alpha, float2 u) {
  const float3 vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));
  const float lensq = vh.x * vh.x + vh.y * vh.y;
  const float3 t1 = lensq > 0 ? float3(-vh.y, vh.x, 0) * rsqrt(lensq) : float3(1, 0, 0);
  const float3 t2 = cross(vh, t1);
  const float r = sqrt(u.x), phi = 2 * kPi * u.y;
  const float p1 = r * cos(phi);
  const float s = 0.5 * (1 + vh.z);
  const float p2 = (1 - s) * sqrt(max(0.0, 1 - p1 * p1)) + s * r * sin(phi);
  const float3 nh = p1 * t1 + p2 * t2 + sqrt(max(0.0, 1 - p1 * p1 - p2 * p2)) * vh;
  return normalize(float3(alpha * nh.x, alpha * nh.y, max(1e-6, nh.z)));
}

float PathEmissiveCap(bool emissive_on, uint model, uint emissive_code, float alpha, bool is_char) {
  if (!emissive_on || model == kGameHair) return 0.0;
  if (emissive_code == 31u) return 1e6;
  const float scale = (emissive_code > 0u ? float(emissive_code) : 16.0) * (1.0 / 16.0);
  const float cap = min(400.0 * scale, (0.20 * scale) / (alpha * alpha + 0.0003));
  return is_char ? min(cap, 8.0 * scale) : cap;
}
#endif

#if PATH_INDIRECT_BASE

// Pass 1 of Software-SER PathIndirect: ultra-lean high-occupancy environment diffuse pass (~25 KB DXIL, 4 TraceRayInline
// sites). Warp-packed checkerboard maps Warp 0 (lanes 0..31) to the 32 even checkerboard pixels of each 8x8 tile (100%
// active tracing) and Warp 1 (lanes 32..63) to the 32 odd pixels (zero-cost groupshared edge-aware bilateral combine
// from Warp 0's 4 cardinal neighbors, with rare isolated 1-pixel edge fallback). Simultaneously compacts Satin Specular
// (counts.x, front), Mirror Specular (counts.y, back), and Characters (counts.z, second half) for overlapped tail passes.
groupshared float gs_z[64];
groupshared uint gs_n[64];
groupshared uint2 gs_rad[64];

[numthreads(64, 1, 1)] void PathIndirectBase(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const bool worked = ProbesWork();
  if (group.x == 0 && group.y == 0 && lane == 0) Out.Store(4u, worked ? 1u : 0u);
  if (!worked) return;

  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  // Warp-packed checkerboard: Warp 0 (lane < 32) = all 32 even pixels; Warp 1 (lane >= 32) = all 32 odd pixels.
  const uint half_lane = lane & 31u;
  const uint py = half_lane >> 2u;
  const uint parity = ((lane >> 5u) ^ py ^ frame) & 1u;
  const uint px = ((half_lane & 3u) << 1u) | parity;
  const uint local_i = py * 8u + px;
  const uint2 id = group.xy * 8u + uint2(px, py);
  const bool in_rect = id.x < rect_size.x && id.y < rect_size.y;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint idx = id.y * rect_size.x + id.x;
  const uint frame_at = 288u + n_pixels * 4u + idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + idx * 4u;

  float device_z = 0.0;
  bool valid = false;
  if (in_rect) {
    device_z = Depth.Load(int3(pixel, 0));
    if (device_z > 0.0) {
      valid = true;
    } else {
      Out.Store2(frame_at, uint2(0u, 0u));
      Out.Store(hit_at, asuint(65504.0));
    }
  }

  SurfaceRays s = (SurfaceRays)0;
  uint kind = 0u;
  bool is_metal = false;
  bool need_diff = false;
  bool need_spec = false;
  bool reuse_rough_spec = false;
  float roughness = 1.0;

  if (valid) {
    s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    const float4 gb = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(gb.a * 255.0)) & 15u;
    const float metallic = model == kGameEye ? 0.0 : gb.r;
    roughness = max(0.04, GameRoughness(gb.b, model));
    kind = model == kGameHair ? 2u : DynamicSurfaceKind(s.surface);
    const bool is_skin = model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile || model == 2u;
    is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
    need_diff = !is_metal;
    const float glossy_cut = quality == 0u ? 0.20 : quality == 1u ? 0.35 : 0.45;
    need_spec = model != kGameHair && model != 0u && !is_skin && (metallic >= 0.10 || roughness < glossy_cut);
    reuse_rough_spec = !need_spec && model != kGameHair && model != 0u;
  }

  // Software-SER compaction (1 atomic per warp per queue; all 32 lanes participate uniformly).
  const bool defer_char = valid && kind == 2u;
  const bool defer_satin = valid && kind != 2u && need_spec && roughness >= kMirrorRoughCut;
  const bool defer_mirror = valid && kind != 2u && need_spec && roughness < kMirrorRoughCut;
  const uint packed_id = id.x | (id.y << 15) | (is_metal ? 0x80000000u : 0u);
  {
    const uint s_lanes = WaveActiveCountBits(defer_satin), s_before = WavePrefixCountBits(defer_satin);
    uint s_base = 0;
    if (WaveIsFirstLane() && s_lanes > 0) ScreenProbes.InterlockedAdd(kPixelListCountAt, s_lanes, s_base);
    s_base = WaveReadLaneFirst(s_base);
    if (defer_satin) ScreenProbes.Store(kPixelListAt + (s_base + s_before) * 4, packed_id);

    const uint m_lanes = WaveActiveCountBits(defer_mirror), m_before = WavePrefixCountBits(defer_mirror);
    uint m_base = 0;
    if (WaveIsFirstLane() && m_lanes > 0) ScreenProbes.InterlockedAdd(kPixelListCountAt + 4, m_lanes, m_base);
    m_base = WaveReadLaneFirst(m_base);
    if (defer_mirror) ScreenProbes.Store(kPixelListAt + (n_pixels - 1u - (m_base + m_before)) * 4, packed_id);

    const uint c_lanes = WaveActiveCountBits(defer_char), c_before = WavePrefixCountBits(defer_char);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) ScreenProbes.InterlockedAdd(kPixelListCountAt + 8, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (defer_char) ScreenProbes.Store(kPixelListAt + (n_pixels + c_base + c_before) * 4, id.x | (id.y << 15));
  }

  const bool do_env_diff = valid && kind != 2u && need_diff;
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float diff_em_cap = emissive_on ? 80.0 : 0.0;
  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  float open = 1.0;

  // Single GatherRaySharcFast call site shared by Warp 0 (pass 0) and Warp 1's rare isolated-edge fallback (pass 1)
  // so DXC emits only one SafeRayOrigin + GatherRaySharcFast (~30 KB DXIL, 4 Traces -> maximum SM occupancy).
  [loop] for (uint pass = 0u; pass < 2u; ++pass) {
    bool trace_now = false;
    if (pass == 0u) {
      if (lane < 32u) {
        gs_z[local_i] = 0.0;
        trace_now = do_env_diff;
      }
    } else if (lane >= 32u && do_env_diff) {
      float3 rad_sum = 0;
      float open_sum = 0;
      float t_sum = 0;
      float t_cnt = 0;
      float w_sum = 0;
      [unroll] for (uint k = 0; k < 4; ++k) {
        const int nx = int(px) + (k == 0 ? -1 : k == 1 ? 1 : 0);
        const int ny = int(py) + (k == 2 ? -1 : k == 3 ? 1 : 0);
        if (nx < 0 || nx >= 8 || ny < 0 || ny >= 8) continue;
        const uint ni = uint(ny) * 8u + uint(nx);
        const float nz = gs_z[ni];
        if (!(nz > 0.0) || abs(nz - device_z) > 0.04 * device_z) continue;
        const float ndot = dot(UnpackDirection(gs_n[ni]), s.normal);
        if (ndot < 0.80) continue;
        const uint2 pr = gs_rad[ni];
        const float3 nr = float3(f16tof32(pr.x), f16tof32(pr.x >> 16), f16tof32(pr.y));
        const float nt = f16tof32(pr.y >> 16);
        rad_sum += nr;
        open_sum += (nt < 0.0 || nt > kFloorOcclusion) ? 1.0 : 0.0;
        if (nt >= 0.0) {
          t_sum += nt;
          t_cnt += 1.0;
        }
        w_sum += 1.0;
      }
      if (w_sum > 0.0) {
        const float inv_w = 1.0 / w_sum;
        diff_rad = rad_sum * inv_w;
        open = open_sum * inv_w;
        diff_first_t = t_cnt > 0.0 ? (t_sum / t_cnt) : -1.0;
      } else {
        trace_now = true;
      }
    }
    if (trace_now) {
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
      const float3 ray_origin = SafeRayOrigin(s);
      const float3 direction = RayDirectionWhite(s, pixel, frame, 0u);
      diff_rad = GatherRaySharcFast(ray_origin, direction, sky, state, diff_first_t, trace_mask, true, diff_em_cap,
                                    false);
      open = (diff_first_t < 0.0 || diff_first_t > kFloorOcclusion) ? 1.0 : 0.0;
      if (pass == 0u) {
        const float packed_t = diff_first_t < 0.0 ? -1.0 : min(diff_first_t, 60000.0);
        gs_z[local_i] = device_z;
        gs_n[local_i] = PackDirection(s.normal);
        gs_rad[local_i] =
            uint2(f32tof16(min(diff_rad.r, 60000.0)) | (f32tof16(min(diff_rad.g, 60000.0)) << 16),
                  f32tof16(min(diff_rad.b, 60000.0)) | (f32tof16(packed_t) << 16));
      }
    }
    if (pass == 0u) GroupMemoryBarrierWithGroupSync();
  }

  if (!do_env_diff) return;

  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 irradiance = diff_rad;
  if (floor_on) {
    // Rotating 4x4 fit stride guaranteed to land on Warp 0 (even checkerboard) every frame and cover all 16 slots / 16 f.
    const uint x_slot = (frame >> 1) & 3u;
    const uint y_slot = (((frame >> 3) & 1u) << 1u) | (((frame >> 1) ^ frame) & 1u);
    uint cell_i;
    if (lane < 32u && !g_first_dynamic && kind == 0u && (id.x & 3u) == x_slot && (id.y & 3u) == y_slot &&
        pre_exposure > 0.0) {
      const float4 bake = EnvironmentIrradianceB[pixel];
      if (bake.a != 0.0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
        const float3 diff = clamp(bake.rgb / pre_exposure - diff_rad, -kFloorClamp, kFloorClamp);
        if (all(isfinite(diff))) {
          const int3 q = int3(round(diff * kFloorScale));
          const uint at = FloorSumsAt(cell_i, 0u);
          ScreenProbes.InterlockedAdd(at, asuint(q.x));
          ScreenProbes.InterlockedAdd(at + 4, asuint(q.y));
          ScreenProbes.InterlockedAdd(at + 8, asuint(q.z));
          ScreenProbes.InterlockedAdd(at + 12, 1u);
          ScreenProbes.InterlockedAdd(at + 16, uint(round(open * 256.0)));
        }
      }
    }
    irradiance += FloorAt(world, 0u) * (open * kEnvFloorGain);
  }
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);

  if (!need_spec) {
    if (reuse_rough_spec) {
      const float w_out = (sky_to_composite && diff_first_t < 0.0) ? -1.0 : 1.0;
      Out.Store2(frame_at,
                 uint2(f32tof16(diff_rad.r) | (f32tof16(diff_rad.g) << 16), f32tof16(diff_rad.b) | (f32tof16(w_out) << 16)));
      Out.Store(hit_at, asuint(diff_first_t >= 0.0 ? diff_first_t : 65504.0));
    } else {
      Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
      Out.Store(hit_at, asuint(65504.0));
    }
  }
}

#elif PATH_INDIRECT_SPEC_SATIN

// Pass 2a of Software-SER PathIndirect: compacted satin/glossy environment reflections (roughness >= 0.12). Only 2
// TraceRayInline sites (SafeRayOrigin + GatherRaySharcFast), 100% warp-coherent SHaRC + 2nd-bounce metallic reflections.
[numthreads(64, 1, 1)] void PathIndirectSpecSatin(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
  const uint count = min(ScreenProbes.Load(kPixelListCountAt), n_pixels);
  if (idx >= count) return;

  const uint packed = ScreenProbes.Load(kPixelListAt + idx * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const bool is_metal = (packed >> 31) != 0u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = 288u + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float roughness = max(0.04, GameRoughness(gb.b, model));
  const float alpha = roughness * roughness;

  const uint frame = rays_and_frame >> 16;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint emissive_code = (rays_and_frame >> 8) & 31u;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  float3 t, b;
  Basis(s.normal, t, b);
  const float3 v_local = float3(dot(v, t), dot(v, b), max(1e-5, dot(v, s.normal)));
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x51F3u)));
  const float3 h_local = PathSampleGgxVndf(v_local, alpha, float2(Random(state), Random(state)));
  const float3 h = normalize(h_local.x * t + h_local.y * b + h_local.z * s.normal);
  const float3 l = reflect(-v, h);

  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float emissive_cap = PathEmissiveCap(emissive_on, model, emissive_code, alpha, false);
  float3 rad = 0;
  float first_t = -1.0;
  float hit = 65504.0;
  if (dot(s.normal, l) > 0.0) {
    if (dot(l, s.geometric) > 0.0) {
      rad = GatherRaySharcFast(SafeRayOrigin(s), l, sky, state, first_t, trace_mask, !sky_to_composite, emissive_cap,
                               true);
      if (first_t >= 0.0) hit = first_t;
    } else {
      hit = 0.0;
    }
  }
  const float w_out = (sky_to_composite && first_t < 0.0) ? -1.0 : 1.0;
  Out.Store2(frame_at, uint2(f32tof16(rad.r) | (f32tof16(rad.g) << 16), f32tof16(rad.b) | (f32tof16(w_out) << 16)));
  Out.Store(hit_at, asuint(hit));
  if (is_metal) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float open = hit > kFloorOcclusion ? 1.0 : 0.0;
    const float3 irradiance = floor_on ? FloorAt(world, 0u) * (open * kEnvFloorGain) : 0;
    EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);
  }
}

#elif PATH_INDIRECT_SPEC_MIRROR

// Pass 2b of Software-SER PathIndirect: compacted sharp mirror environment reflections (roughness < 0.12, ~2-5% of
// pixels). Evaluates exact direct sun + RIS-16 lamps + vivid emissives + SHaRC 2nd-bounce metallic reflections.
[numthreads(64, 1, 1)] void PathIndirectSpecMirror(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
  const uint count = min(ScreenProbes.Load(kPixelListCountAt + 4u), n_pixels);
  if (idx >= count) return;

  const uint packed = ScreenProbes.Load(kPixelListAt + (n_pixels - 1u - idx) * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const bool is_metal = (packed >> 31) != 0u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = 288u + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float roughness = max(0.04, GameRoughness(gb.b, model));
  const float alpha = roughness * roughness;

  const uint frame = rays_and_frame >> 16;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint emissive_code = (rays_and_frame >> 8) & 31u;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  float3 t, b;
  Basis(s.normal, t, b);
  const float3 v_local = float3(dot(v, t), dot(v, b), max(1e-5, dot(v, s.normal)));
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x7A21u)));
  const float3 h_local = PathSampleGgxVndf(v_local, alpha, float2(Random(state), Random(state)));
  const float3 h = normalize(h_local.x * t + h_local.y * b + h_local.z * s.normal);
  const float3 l = reflect(-v, h);

  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float emissive_cap = PathEmissiveCap(emissive_on, model, emissive_code, alpha, false);
  float3 rad = 0;
  float first_t = -1.0;
  float3 first_normal = 0;
  float hit = 65504.0;
  if (dot(s.normal, l) > 0.0) {
    if (dot(l, s.geometric) > 0.0) {
      rad = GatherRayAt(SafeRayOrigin(s), 0, l, GATHER_HITS, sky, state, first_t, first_normal, trace_mask,
                        !sky_to_composite, 0.0, 0, false, emissive_cap, false, true);
      if (first_t >= 0.0) hit = first_t;
    } else {
      hit = 0.0;
    }
  }
  const float w_out = (sky_to_composite && first_t < 0.0) ? -1.0 : 1.0;
  Out.Store2(frame_at, uint2(f32tof16(rad.r) | (f32tof16(rad.g) << 16), f32tof16(rad.b) | (f32tof16(w_out) << 16)));
  Out.Store(hit_at, asuint(hit));
  if (is_metal) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float open = hit > kFloorOcclusion ? 1.0 : 0.0;
    const float3 irradiance = floor_on ? FloorAt(world, 0u) * (open * kEnvFloorGain) : 0;
    EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);
  }
}

#elif PATH_INDIRECT_CHAR

// Pass 2c of Software-SER PathIndirect: compacted character pixels (~4-8% of screen, zero warp stalls on background).
// Full-rate 2-ray face/skin diffuse (never checkerboarded) + 2-ray glossy/metal specular (or 1-ray SHaRC cloth specular)
// with hue-preserving 30-nit firefly cap for silky faces and sparkle-free weapons in motion.
[numthreads(64, 1, 1)] void PathIndirectChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
  const uint count = min(ScreenProbes.Load(kPixelListCountAt + 8u), n_pixels);
  if (idx >= count) return;

  const uint packed = ScreenProbes.Load(kPixelListAt + (n_pixels + idx) * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = 288u + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float metallic = model == kGameEye ? 0.0 : gb.r;
  const float roughness = max(0.04, GameRoughness(gb.b, model));
  const float alpha = roughness * roughness;

  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint emissive_code = (rays_and_frame >> 8) & 31u;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const bool is_skin = model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile || model == 2u;
  const bool is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
  const bool need_diff = !is_metal;
  const float glossy_cut = quality == 0u ? 0.20 : quality == 1u ? 0.35 : 0.45;
  const bool need_spec = model != kGameHair && model != 0u && !is_skin && (metallic >= 0.10 || roughness < glossy_cut);
  const bool reuse_rough_spec = !need_spec && model != kGameHair && model != 0u;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;

  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  if (need_diff) {
    const uint d_rays = quality >= 2u ? 2u : 1u;
    float open_sum = 0.0;
    const float diff_em_cap = emissive_on ? 25.0 : 0.0;
    [loop] for (uint r = 0u; r < d_rays; ++r) {
      float first_t = -1.0;
      float3 first_normal = 0;
      const float3 direction = RayDirectionWhite(s, pixel, frame, r);
      const float3 rad = GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal,
                                     trace_mask, true, 100.0, 0, false, diff_em_cap, true, false);
      diff_rad += rad;
      open_sum += (first_t < 0.0 || first_t > kFloorOcclusion) ? 1.0 : 0.0;
      if (r == 0u) diff_first_t = first_t;
    }
    const float inv_d = 1.0 / float(d_rays);
    diff_rad *= inv_d;
    const float open = open_sum * inv_d;
    float3 irradiance = diff_rad;
    if (floor_on) {
      const float4 bake = EnvironmentIrradianceB[pixel];
      uint cell_i;
      if (!g_first_dynamic && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u) && bake.a != 0.0 &&
          pre_exposure > 0.0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
        const float3 diff = clamp(bake.rgb / pre_exposure - diff_rad, -kFloorClamp, kFloorClamp);
        if (all(isfinite(diff))) {
          const int3 q = int3(round(diff * kFloorScale));
          const uint at = FloorSumsAt(cell_i, 1u);
          ScreenProbes.InterlockedAdd(at, asuint(q.x));
          ScreenProbes.InterlockedAdd(at + 4, asuint(q.y));
          ScreenProbes.InterlockedAdd(at + 8, asuint(q.z));
          ScreenProbes.InterlockedAdd(at + 12, 1u);
          ScreenProbes.InterlockedAdd(at + 16, uint(round(open * 256.0)));
        }
      }
      irradiance += FloorAt(world, 1u) * (open * kCharFloorGain);
    }
    EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);
  }

  if (need_spec) {
    const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
    float3 t, b;
    Basis(s.normal, t, b);
    const float3 v_local = float3(dot(v, t), dot(v, b), max(1e-5, dot(v, s.normal)));
    const bool sharp_char = metallic >= 0.20 || roughness < 0.35;
    const uint s_rays = sharp_char ? 2u : 1u;
    // Converged SHaRC irradiance on character specular (roughness >= 0.15) eliminates lamp-sampling sparkles on
    // swinging weapons/armor AND avoids secondary shadow/lamp rays on ~95% of character specular warps.
    const bool spec_use_sharc = roughness >= 0.15;
    const float spec_reach = (!sharp_char && roughness >= 0.40) ? 100.0 : 0.0;
    const bool spec_sky_out = sky_to_composite && spec_reach == 0.0 && s_rays == 1u;
    const float emissive_cap = PathEmissiveCap(emissive_on, model, emissive_code, alpha, true);
    float3 rad_sum = 0;
    float hit_sum = 0;
    uint hit_n = 0;
    float first_t_last = -1.0;
    [loop] for (uint sr_i = 0u; sr_i < s_rays; ++sr_i) {
      const float3 h_local = PathSampleGgxVndf(v_local, alpha, float2(Random(state), Random(state)));
      const float3 h = normalize(h_local.x * t + h_local.y * b + h_local.z * s.normal);
      const float3 l = reflect(-v, h);
      float first_t = -1.0;
      float3 first_normal = 0;
      if (dot(s.normal, l) > 0.0) {
        if (dot(l, s.geometric) > 0.0) {
          float3 s_rad = GatherRayAt(ray_origin, 0, l, GATHER_HITS, sky, state, first_t, first_normal, trace_mask,
                                     !spec_sky_out, spec_reach, 0, false, emissive_cap, spec_use_sharc, sharp_char);
          const float s_lum = dot(s_rad, float3(0.2126, 0.7152, 0.0722));
          if (s_lum > 30.0) s_rad *= 30.0 / s_lum;
          rad_sum += s_rad;
          if (first_t >= 0.0) {
            hit_sum += first_t;
            ++hit_n;
          }
        } else {
          ++hit_n;
        }
      }
      first_t_last = first_t;
    }
    const float3 rad = rad_sum * (1.0 / float(s_rays));
    const float hit = hit_n > 0u ? (hit_sum / float(hit_n)) : 65504.0;
    const float w_out = (spec_sky_out && first_t_last < 0.0) ? -1.0 : 1.0;
    Out.Store2(frame_at, uint2(f32tof16(rad.r) | (f32tof16(rad.g) << 16), f32tof16(rad.b) | (f32tof16(w_out) << 16)));
    Out.Store(hit_at, asuint(hit));
    if (!need_diff) {
      const float open = (hit_n == 0u || hit > kFloorOcclusion) ? 1.0 : 0.0;
      const float3 irradiance = floor_on ? FloorAt(world, 1u) * (open * kCharFloorGain) : 0;
      EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);
    }
  } else if (reuse_rough_spec) {
    Out.Store2(frame_at,
               uint2(f32tof16(diff_rad.r) | (f32tof16(diff_rad.g) << 16), f32tof16(diff_rad.b) | (f32tof16(1.0) << 16)));
    Out.Store(hit_at, asuint(diff_first_t >= 0.0 ? diff_first_t : 65504.0));
  } else {
    Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
    Out.Store(hit_at, asuint(65504.0));
  }
}

#endif

#endif
