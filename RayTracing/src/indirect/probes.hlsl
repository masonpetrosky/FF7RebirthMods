// Stage 5's light (docs/plan.md, stage 5, "Step 2, revised after session 37"): dynamic irradiance probes, DDGI's
// (Majercik et al. 2019, "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields"; 2021, "Scaling
// Probe-Based Real-Time Dynamic Global Illumination for Production"), the real-time form of the game's own probe bake.
// Three cascades of kDims probes round the camera (src/indirect/probes.cpp places them: each cascade's lattice starts at the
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
//       and on from update to update, and the light round it pulsed). Into Rays:
//       16 bytes a ray (RayRecord), rays + kFixedRays a probe.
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

#include "indirect/probes_common.hlsli"
#include "lighting/game_surface.hlsli"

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
  if (!UpdatedProbe(k, ci, p, cell)) return;
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  if (!fresh && !InPart(c, cell)) return;  // (Blend the same)
  const uint shots = responsive >> kShotShift, since = fresh ? 0 : (shots - (s.flags >> kSeenShotShift)) & kSeenShots;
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
  RayFound found = (RayFound)0;
  found.distance = probe_max_distance;
  uint marks = 0;  // of the lamps whose reach it met: a change, a cut since the probe's last update (lamps.hlsli)
  uint p_state = Hash(p * 0x9E3779B9u ^ Hash(r * 0x85EBCA6Bu ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x51A7u)));
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    const bool masked = t == masked_t;
    if (!query.CommittedTriangleFrontFace() && !masked) {
      found.distance = -t;  // inside geometry
    } else if (fixed) {
      found.distance = t;   // the state's ray: no light
    } else {
      found.distance = t;
      const float3 hit = ray.Origin + ray.Direction * t;
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      const float bias = normal_bias + normal_scale * length(hit - camera);
      const float3 normal = HitNormal(query, ray.Direction);
      const float3 albedo = HitAlbedo(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                      query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics());
      float3 sun = SunToward(normal);
      if (any(sun > 0) && !SunSeen(hit, normal, bias, kStatic)) sun = 0;
      const float3 lamps = LampsOverPiStochastic(hit, normal, bias, kStatic, pre, p_state, marks, true, shots, since);
      if ((marks & FF7RT_LAMP_MARKED) != 0) State.InterlockedOr(p * kStateBytes + 12, kLampMarked);  // (its flags)
      float3 bounced = 0;
      if ((probe_flags & kOneBounce) == 0)
        ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, true, false, t);
      const float bounced_day = any(bounced > 0) ? g_day : 0;
      found.day = albedo * (sun + bounced * bounced_day) * DayKeeps(1, 1);
      found.rest = albedo * (lamps + bounced * (1 - bounced_day)) * DayKeeps(0, 1);
      found.cut = (marks & FF7RT_LAMP_CUT) != 0;
    }
  } else if (sky_on != 0 && !fixed) {
    found.day = SkyShare(ray) * BounceSky() * DayKeeps(1, 1);
  }
  // (A degenerate hit: a NaN would stay.)
  if (!all(isfinite(found.day + found.rest))) found.day = found.rest = 0;
  Rays.Store4((k * RayStride() + r) * 16, fixed ? uint4(0u, 0u, 0u, asuint(found.distance)) : RayRecord(found));
}

#elif PROBE_BLEND

#include "indirect/probes_blend.hlsli"

#elif PROBE_EYE

#include "indirect/probes_eye.hlsli"

#elif PROBE_ASKED

// The probes that the picture needs known at once, for updates of their own after a cut (RecordUpdateAsked). A pixel of
// every 8 x 8, another in each frame, asks for eight of them; each that was not asked yet is listed.
//   The people in it take their light from some. A character's rays end after a metre (kCharReach), and what comes from
// past that the few probes there tell, for a whole arm or a door the same (far_light.hlsli): a cut that begins their light
// again leaves them with what their first rays happened to meet, and the leg was twice too bright for a third of a second.
// They ask for the probes round the place where a pixel's open rays end or one of them does.
//   With `updated` 0: the marks and the count cleared, 16 bytes a thread.
void AskFor(Cascade c, int3 base) {
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, i >> 2);
    const uint p = IndexOfCell(c, c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1)), bit = 1u << (p & 31);
    uint was, n;
    State.InterlockedOr(kAskedMarksAt + (p >> 5) * 4, bit, was);
    if ((was & bit) != 0) continue;
    const ProbeState probe = LoadState(p);
    if ((probe.flags & kActive) == 0 && probe.updates >= kRelocateUpdates) continue;  // in geometry, and stays there
    State.InterlockedAdd(kAskedAt, 1u, n);
    if (n < kAskedMost) State.Store(kAskedListAt + n * 4, p);
  }
}
[numthreads(8, 8, 1)] void Asked(uint3 id : SV_DispatchThreadID) {
  if (updated == 0) {
    const uint at = kAskedAt + (id.x * 8 + id.y) * 16;
    if (at < kAskedListAt) State.Store4(at, uint4(0, 0, 0, 0));
    return;
  }
  if (!ProbesWork()) return;
  const uint frame = rays_and_frame >> 16;
  const uint h = Hash(id.x ^ Hash(id.y ^ Hash(frame)));
  const uint2 at = id.xy * 8 + uint2(h & 7, (h >> 3) & 7);
  if (any(at >= uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy))) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + at;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const bool body = IsBody(uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u) ||
                    DynamicSurfaceKind(s.surface) == 2u;
  if (!body) {
    // In a daylit room EyeRaise depends on a few probes next to each visible surface.
    // Update the nearest six metres after a cut. Match ProbesIrradianceFast's lookup
    // with the surface normal as both n and v. Keep the other cascades on their schedule.
    const float3 world = s.surface - pre;
    const Cascade c = cascades[0];
    if (Luminance(BounceSky()) * pre_exposure <= 8 || length(world - centre) > 6 * c.spacing ||
        CascadeEdge(c, world) < 0.5)
      return;
    const float3 p = world + s.normal * ((normal_lift + view_lift) * c.spacing);
    AskFor(c, int3(floor(p / c.spacing)) - c.origin);
    return;
  }
  const float3 way = (h & 64u) != 0 ? s.normal * (2.0 / 3.0) : RayDirectionWhite(s, pixel, frame, 0u);
  const float3 world = s.surface + way * kCharReach - pre;
  uint ci = 0;
  while (ci < kCascades && CascadeEdge(cascades[ci], world) < 0.5) ++ci;
  if (ci == kCascades) return;
  AskFor(cascades[ci], int3(floor(world / cascades[ci].spacing)) - cascades[ci].origin);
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
  if (!ProbesIrradiance(s.over - pre, s.normal, toward_camera, s.geometric, irradiance))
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
  const float3 sky = BounceSky();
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

#include "indirect/probes_pixel.hlsli"

#elif PROBE_PIXEL_BEGIN

#include "indirect/pixel_lists.hlsli"
// The lists' counts.
[numthreads(1, 1, 1)] void PixelBegin() { WorkBuf.Store4(kPixelListCountAt, uint4(0, 0, 0, 0)); }

#elif PROBE_PIXEL_EXTRA

#include "indirect/probes_extra.hlsli"

#elif MOVING_UPDATE

#include "indirect/probes_moving.hlsli"

#elif BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST || BOUNCE_UPDATE || BOUNCE_EMISSIVE

#include "indirect/probes_bounce.hlsli"

#endif
