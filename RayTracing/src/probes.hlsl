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
//       and on from update to update, and the light round it pulsed); and with some of them what the lamps give the probe
//       itself (StraightLight). Into Rays: 16 bytes a ray (RayRecord), rays + kFixedRays a probe.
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
#include "game_surface.hlsli"

static const uint kStraightSample = 0x80000000u;  // (a fixed ray's record: it has such a sample)

#if PROBE_TRACE

static const float kMostOfGlow = 400;  // nits: the most that a sample of what glows brings (as a lamp's, lamps.hlsli)

// The bake's cell for a probe: one of the eight round it by their nearness, but none whose middle lies behind a wall by
// the probe's own distance map (a house's walls are thinner than a cell, and behind them is the day): the one across
// from that instead.
DayAt ProbeDay(uint p, float spacing, float3 at, bool fresh, inout uint state) {
  DayAt place = DayPlace(at, 0, state);
  if (fresh || !DayBaked(place)) return place;
  const float3 x = (at - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz) / GridCellCm(0) - 0.5;
  const int3 low = int3(floor(x)), cell = int3(floor(x + DayNear(place.near)));
  const float3 to = (float3(cell) - x) * GridCellCm(0);
  const float far = length(to);
  if (far > 1 && SampleDistance(p, to / far).x * spacing < far) DayWord(0, 2 * low + 1 - cell, place.cell);
  return place;
}

// The light of the lamps and of what glows on a surface at a probe that faces `way` (over pi, nits), and which lamps
// changed there (lamps.hlsli's marks, over kStraightSample). The fixed rays go as much to every side as to any other: the
// mean over them is that light from all round.
uint2 StraightLight(float3 at, float3 way, float3 pre, uint shots, uint since, inout uint state) {
  uint marks;
  float light = Luminance(LampsOverPiStochastic(at, way, 0.0, kStatic, pre, state, marks, true, shots, since));
  light += Luminance(GlowsOverPi(at, way, at, kStatic, pre, true, state));
  return uint2(asuint(isfinite(light) ? light : 0.0), kStraightSample | marks);
}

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
  // What glows is found on the GPU, and comes a few frames after the cut that brought it (glow.hpp): as other lamps do.
  const bool glows_came = since != 0 && (responsive & kGlowsChanged) != 0, all_glows = fresh || glows_came;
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
  RayFound found = (RayFound)0;  // (met: the day's light before any is held back, DayBrings)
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
      const DayAt here = ProbeDay(p, c.spacing, ray.Origin, fresh, p_state),
                  there = DayPlace(hit, DayMet(normal, ray.Direction, t), p_state);
      float3 sun = SunToward(there, normal);
      if (any(sun > 0) && !SunSeen(hit, normal, bias, kStatic)) sun = 0;
      if (any(sun > 0)) sun *= DaySun(there, normal, Luminance(albedo * sun));
      float3 lamps = LampsOverPiStochastic(hit, normal, bias, kStatic, pre, p_state, marks, true, shots, since);
      // (What glows: at one ray's end of four, for all of them.)
      if (all_glows || (r & 3u) == (s.updates & 3u)) {
        const float3 glows = GlowsOverPi(hit, normal, hit + normal * bias, kStatic, pre, true, p_state);
        lamps += glows * min(all_glows ? 1.0 : 4.0, kMostOfGlow / max(Luminance(glows), 1e-9));
        if (glows_came && any(glows > 0)) marks |= FF7RT_LAMP_CUT;
      }
      if ((marks & FF7RT_LAMP_MARKED) != 0) State.InterlockedOr(p * kStateBytes + 12, kLampMarked);  // (its flags)
      float3 bounced = 0;
      if ((probe_flags & kOneBounce) == 0)
        ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, true, false, t,
                         DayBright(there.cell));
      const float bounced_day = any(bounced > 0) ? g_day : 0;
      found.day = albedo * (sun + bounced * bounced_day);
      found.rest = albedo * (lamps + bounced * (1 - bounced_day)) * DayKeeps(0, 1);
      found.met = Luminance(found.day);
      if (found.met > 0) found.day *= DayThrough(here, 1, ray.Direction, found.met, 1);
      found.cut = (marks & FF7RT_LAMP_CUT) != 0;
    }
  } else if (sky_on != 0 && !fixed) {
    found.day = SkyShare(ray.Direction) * BounceSky();
    found.met = Luminance(found.day);
    found.day *= DaySky(ProbeDay(p, c.spacing, ray.Origin, fresh, p_state), 1, ray.Direction, found.day);
  }
  // (A degenerate hit: a NaN would stay.)
  if (!all(isfinite(found.day + found.rest)) || !isfinite(found.met)) found.day = found.rest = found.met = 0;
  uint4 record = RayRecord(found);
  if (fixed) {  // (all of them in a probe's first update and after a cut, else an eighth, another each time)
    const uint f = r - rays;
    const bool asks = (FillLeast() > 0 || DayMostRaise().x > 1) &&
                      (fresh || since != 0 || (f & 7u) == (s.updates & 7u));
    record.xy = asks ? StraightLight(ray.Origin, FixedRayDirection(f), pre, shots, since, p_state) : 0;
    if (glows_came) record.y |= FF7RT_LAMP_CUT;
    record.w = asuint(found.distance);
  }
  Rays.Store4((k * RayStride() + r) * 16, record);
}

#elif PROBE_BLEND

groupshared float4 g_rays[kMaxRays];        // the probe's turned rays: the day's light, signed distance
groupshared float3 g_rest[kMaxRays];        // the light that is not the day's
groupshared float2 g_met[kMaxRays];         // the daylight they met (nits), and 1 where a cut changed the lamps
groupshared float3 g_directions[kMaxRays];  // and their directions
groupshared float g_fixed[kFixedRays];      // its fixed rays' signed distances (the state's)
groupshared uint2 g_straight[kFixedRays];   // and what the lamps give the probe itself (StraightLight; 0: not asked)
groupshared float4 g_irradiance[kIrradianceInside * kIrradianceInside];  // and what of it is not the day's
groupshared float g_brings[kIrradianceInside * kIrradianceInside];       // the daylight our scene brings (DayBrings)
groupshared float2 g_distance[kDistanceInside * kDistanceInside];

// What a texel of the irradiance maps keeps of its updates (probes_common.hlsli, "Each irradiance texel's hysteresis"):
// the day's light and what is not (lamps, fires, what glows), the daylight our scene brings (DayBrings), w and u, and
// how many updates each of the three means is made of.
struct TexelMean {
  float3 day, rest;
  float brings, w, u, n, n_rest, n_brings;
};
TexelMean LoadMean(uint at) {
  const uint4 a = Irradiance.Load4(at), b = Irradiance.Load4(at + 16);
  const uint counts = Irradiance.Load(at + kMeanCountsAt);
  TexelMean m;
  m.day = asfloat(a.xyz);
  m.rest = asfloat(uint3(a.w, b.xy));
  m.brings = asfloat(b.z);
  m.w = f16tof32(b.w);
  m.u = f16tof32(b.w >> 16);
  m.n = float(counts & 0xFFFu);
  m.n_rest = float((counts >> 12) & 0xFFFu);
  m.n_brings = float(counts >> 24);
  return m;
}
void StoreMean(uint at, TexelMean m) {
  Irradiance.Store4(at, uint4(asuint(m.day), asuint(m.rest.r)));
  Irradiance.Store4(at + 16, uint4(asuint(m.rest.gb), asuint(m.brings), f32tof16(m.w) | f32tof16(min(m.u, 60000.0)) << 16));
  Irradiance.Store(at + kMeanCountsAt, uint(m.n) | uint(m.n_rest) << 12 | uint(m.n_brings) << 24);
}

static const uint kDistanceTexels = kDistanceInside * kDistanceInside;        // threads 0-195
static const uint kIrradianceTexels = kIrradianceInside * kIrradianceInside;  // threads 196-231
static const uint kIrradianceBorderFirst = 64;  // the distance map's 60 border texels on threads 0-59, these after
// The shape's thread, and the state's. Threads run in waves of 32 and more, and a wave with two parts' threads in it does
// one after the other: next to those of the irradiance the state's thread held up its whole group, and the pass took a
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

// The bake's cell for the place a probe stands at (translated world): the nearest of the eight round it whose middle no
// wall hides from it (its distance map, just blended), else the one it is in. 0: none.
uint2 CellRound(float3 at, float spacing) {
  uint2 found = 0;
  if (!DayGrid()) return found;
  const float3 world = at - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  for (uint level = 0; level < kGridLevels; ++level)
    if (DayWord(level, int3(floor(world / GridCellCm(level))), found)) break;
  float most = 0;
  const float3 x = world / GridCellCm(0) - 0.5;
  const float3 f = frac(x);
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, i >> 2);
    const float3 near = select(corner == 1, f, 1 - f), to = (float3(corner) - f) * GridCellCm(0);
    const float share = near.x * near.y * near.z, far = max(length(to), 1e-3);
    const uint2 t = uint2(clamp((OctFromDirection(to / far) * 0.5 + 0.5) * kDistanceInside, 0.0, kDistanceInside - 1.0));
    if (share <= most || g_distance[t.y * kDistanceInside + t.x].x * spacing < far) continue;
    uint2 word;
    if (!DayWord(0, int3(floor(x)) + corner, word)) continue;
    most = share;
    found = word;
  }
  return found;
}

// The daylight our scene brings to a probe from the side of its texel `i`, as the pixels round it take it: the mean with
// its neighbours on the lattice that it sees and that stand in no brighter place, and no less than its own. By a ledge or
// behind a beam a probe can miss an opening that the surfaces next to it see: taken alone it would let that whole light
// through.
float BringsRound(Cascade c, int3 cell, uint i, float bright) {
  float sum = 2 * g_brings[i], weights = 2;
  [loop] for (uint side = 0; side < 6; ++side) {
    const int3 way = int3(side == 0, side == 1, side == 2) - int3(side == 3, side == 4, side == 5), next = cell + way;
    if (any(next < c.origin) || any(next >= c.origin + kDims)) continue;
    const uint2 t = uint2(clamp((OctFromDirection(float3(way)) * 0.5 + 0.5) * kDistanceInside, 0.0, kDistanceInside - 1.0));
    if (g_distance[t.y * kDistanceInside + t.x].x < 0.9) continue;  // (spacings)
    const uint other = IndexOfCell(c, next);
    const ProbeState s = LoadState(other);
    if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != next) || ProbeOutside(s.flags, bright)) continue;
    sum += asfloat(Irradiance.Load(kTexelMoments + other * kMomentsBytes + i * kTexelMeanBytes + kMeanBringsAt));
    weights += 1;
  }
  return max(g_brings[i], sum / weights);
}

// The light a probe has straight from the lamps and from what glows, from all round (nits): the mean of the last
// kStraightMost samples of it (StraightLight), begun again where a cut brought other lamps, and soon another where one of
// them comes, goes or changes. It is kept behind the shape of the probe's light, with how many samples it is made of.
// It is asked whether that is as much as a part of the artists' light there, `bake`: a sample counts for no more than
// kStraightCap times that, for one rare bright one would take the room's whole fill away for a second.
static const uint kStraightAt = 40;
static const float kStraightMost = 128, kStraightTold = 16, kStraightCap = 16;
float StraightMean(uint p, bool fresh, float bake) {
  const uint at = kLightShapes + p * kShapeBytes + kStraightAt;
  float2 mean = fresh ? 0 : asfloat(Irradiance.Load2(at));
  float sum = 0, samples = 0;
  uint marks = 0;
  for (uint f = 0; f < kFixedRays; ++f) {
    if (g_straight[f].y == 0) continue;
    sum += min(asfloat(g_straight[f].x), kStraightCap * bake);
    samples += 1;
    marks |= g_straight[f].y;
  }
  if ((marks & FF7RT_LAMP_MARKED) != 0) mean.y = min(mean.y, kStraightTold);
  if ((marks & FF7RT_LAMP_CUT) != 0) mean.y = 0;
  samples += mean.y;
  mean = samples > 0 ? float2((mean.x * mean.y + sum) / samples, min(samples, kStraightMost)) : 0;
  Irradiance.Store2(at, asuint(mean));
  return mean.x;
}
// What the room round a probe has of light that is not the day's, as a share of the bake in its cell (x): what its lamps
// give it straight and what comes off the walls. And what it lacks, the day as it is shown counted too (y;
// fill_light.hlsli, RoomLacks). What comes off the walls and the day are by the probe's texels.
float2 ProbeRoom(uint p, bool fresh, uint2 baked) {
  if (!GridBaked(baked)) return 0;
  float4 light = 0;  // (.w: what is not the day's)
  for (uint i = 0; i < kIrradianceTexels; ++i)
    light += g_irradiance[i] *
             ShapeWeight(TexelDirection(uint2(i % kIrradianceInside, i / kIrradianceInside), kIrradianceInside));
  const float bake = GridMean(baked), day = max(Luminance(light.rgb) - light.w, 0);
  const float rest = StraightMean(p, fresh, bake) + light.w, of_bake = rest / max(bake, 1e-9);
  const float raised = day * RaiseOf(bake, day, of_bake, RaisedWithin(bake, DayBright(baked)));
  return float2(of_bake, RoomLacks(rest + raised, bake));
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
  float few = 0;              // how rough a texel's daylight is yet: its spread's square, a share of its own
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
    g_met[r] = float2(ray.met, ray.cut ? 1.0 : 0.0);
    g_directions[r] = ProbeRayDirection(r);
  }
  if (flat < kFixedRays) {
    const uint4 v = Rays.Load4((k * RayStride() + rays + flat) * 16);
    g_fixed[flat] = asfloat(v.w);
    g_straight[flat] = v.xy;
  }
  GroupMemoryBarrierWithGroupSync();
  // The running mean's share, n / (n + 1) after n updates in its cell, up to the hysteresis (the first update whole):
  // each update carries one more bounce, which the 0.97 alone took about 33 updates to let in (session 40: the light
  // "took a second to stabilize").
  const float h = fresh ? 0 : min(hysteresis, float(s.updates) / float(s.updates + 1));
  const uint lights = (responsive >> kLightShift) & 255u, grown = (responsive >> 16) & 255u;  // the changes so far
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
    float brings = 0, cut = 0, weights = 0;  // the daylight they met, and what of them met other lamps than before a cut
    float squares = 0;
    for (uint r = 0; r < rays; ++r) {
      const float w = dot(d, g_directions[r]);
      if (g_rays[r].w < 0 || w <= 0) continue;
      day += w * g_rays[r].rgb;
      rest += w * g_rest[r];
      brings += w * g_met[r].x;
      squares += w * g_met[r].x * w * g_met[r].x;
      cut += w * g_met[r].y;
      weights += w;
    }
    const float over = weights > 0 ? 1 / weights : 0;
    const float spread = brings > 0 ? squares / (brings * brings) : 1;  // (1: all of it by one ray)
    day *= over;
    rest *= over;
    brings *= over;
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
        if ((s.flags >> kGrownShift) != grown) m.n_brings = min(m.n_brings, kDayAfresh);
        if (other_light) m.n_brings = 0;
      }
      TakeIn(m, day, rest, begins, sun_moves, lamps_change, s.updates);
      const float worth = max(float(rays) / kUpdateRays, 1);  // (as in TakeIn)
      brings = m.brings = lerp(brings, m.brings, m.n_brings / (m.n_brings + worth));
      m.n_brings = min(m.n_brings + worth, kDayUpdates);
      few = spread * worth / m.n_brings;
      StoreMean(at, m);
      result = float4(m.day + m.rest, Luminance(m.rest));
    } else if (!fresh) {
      const float4 old = IrradianceTexel(p, t + 1), delta = result - old;
      if (Luminance(delta.rgb) > 4 * max(Luminance(old.rgb), 1e-3)) result = old + delta * 0.25;  // a sudden jump damped
      // The hysteresis as it is, whatever the change: lowered for a change of more than a quarter (DDGI's way to follow a
      // change of light at once), an interior's updates, whose few rays to its windows make each a quarter off, lowered
      // it most of the time and the light drifted in slow waves (session 41; build 6: the drift in Kalm's covered places
      // 2.4% -> 0.6%).
      result = lerp(result, old, h);
    }
    g_irradiance[i] = min(result, kMaxIrradiance);
    g_brings[i] = brings;
  }
  GroupMemoryBarrierWithGroupSync();
  // The irradiance map's own texels, for the pixels to read.
  if (flat >= kDistanceTexels && flat < kDistanceTexels + kIrradianceTexels) {
    const uint i = flat - kDistanceTexels;
    const uint2 texel = 1 + uint2(i % kIrradianceInside, i / kIrradianceInside);
    float brings = g_brings[i];
    if ((probe_flags & kAdaptive) != 0) {
      const float3 stands = float3(cell) * c.spacing + (fresh ? 0 : s.offset);
      brings = BringsRound(c, cell, i, DayBrightAt(stands + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, 0));
      brings *= 1 + kDayFew * few;
      g_brings[i] = brings;  // (for the border)
    }
    Irradiance.Store2(p * kIrradianceBytes + (texel.y * kIrradianceSide + texel.x) * 8, TexelPack(g_irradiance[i], brings));
  }
  // The borders, from the interior just written (group memory): a thread a border texel.
  if (flat < 4 * (kDistanceSide - 1)) {
    const uint2 b = BorderTexel(flat, kDistanceSide);
    const uint2 from = BorderSource(b, kDistanceSide) - 1;
    const float2 v = g_distance[from.y * kDistanceInside + from.x];
    Distance.Store(p * kDistanceBytes + (b.y * kDistanceSide + b.x) * 4, f32tof16(v.x) | (f32tof16(v.y) << 16));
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
    const float3 stands = float3(cell) * c.spacing + n.offset + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const uint2 baked = CellRound(stands, c.spacing);
    const uint bright = BrightCode(DayBright(baked)) << kBrightShift;
    const bool active = !inside && !near_surface;
    n.flags = kLit | (active ? kActive : 0) | (told ? kTold : 0) | (lights << kLightShift) | bright | grown << kGrownShift |
              ((responsive >> kShotShift) & kSeenShots) << kSeenShotShift;
    n.cell = cell;
    n.updates = n.updates + 1;
    const float2 room = ProbeRoom(p, fresh, baked);
    n.rest = room.x;
    n.lacks = room.y;
    StoreState(p, n);
  }
  // The irradiance map's borders wait for its texels' daylight, and nothing else does: whatever comes after the wait makes
  // the pass longer (the shape and the room's sums shared and put there, by 5%).
  GroupMemoryBarrierWithGroupSync();
  if (flat >= kIrradianceBorderFirst && flat < kIrradianceBorderFirst + 4 * (kIrradianceSide - 1)) {
    const uint2 b = BorderTexel(flat - kIrradianceBorderFirst, kIrradianceSide);
    const uint2 from = BorderSource(b, kIrradianceSide) - 1;
    Irradiance.Store2(p * kIrradianceBytes + (b.y * kIrradianceSide + b.x) * 8,
                      TexelPack(g_irradiance[from.y * kIrradianceInside + from.x],
                                g_brings[from.y * kIrradianceInside + from.x]));
  }
}

#elif PROBE_ROOMS

// What the cells between the probes keep of them (room_cells.hlsli).

// The daylight our scene brings to a probe's six sides, along the axes and against them: half way between the texels next
// to each, as SampleIrradiance would find it. (Upward is the map's middle, downward its four corners.) By the probe's own
// mean: what DayBrings goes by, no less than its neighbours' say, is too much as long as they are young, and a room came
// up for a second after a cut.
float BringsTexel(uint p, uint x, uint y) {
  const uint i = (y - 1) * kIrradianceInside + x - 1;
  return asfloat(Irradiance.Load(kTexelMoments + p * kMomentsBytes + i * kTexelMeanBytes + kMeanBringsAt));
}
void BringsSides(uint p, out float3 along, out float3 against) {
  const uint a = kIrradianceInside / 2, b = a + 1, last = kIrradianceInside;
  const float up = BringsTexel(p, a, a) + BringsTexel(p, b, a) + BringsTexel(p, a, b) + BringsTexel(p, b, b);
  const float down =
      BringsTexel(p, 1, 1) + BringsTexel(p, last, 1) + BringsTexel(p, 1, last) + BringsTexel(p, last, last);
  along = 0.5 * float3(BringsTexel(p, last, a) + BringsTexel(p, last, b),
                       BringsTexel(p, a, last) + BringsTexel(p, b, last), 0.5 * up);
  against =
      0.5 * float3(BringsTexel(p, 1, a) + BringsTexel(p, 1, b), BringsTexel(p, a, 1) + BringsTexel(p, b, 1), 0.5 * down);
}

// What the eight probes of cascade `ci` round a point (world, cm) in a place that bright know of it, in the mean, each by
// its nearness and by what it sees of the point. One in a much brighter place stands behind a wall, whatever it sees: of
// the daylight here it knows nothing, of the rest it speaks where no other does. The daylight to a side is that of the four
// probes behind it (kRoomBehind for the others, where those are in the rock): the surface that faces so lies there, and
// the floor under a window sees less of the sky than the air a metre above it.
static const float kRoomBehind = 0.05;
struct RoomMean {
  float3 along, against;  // the daylight to the sides that face along the axes and against them (nits)
  float rest, lacks;      // what the room has of other light, and what it lacks (ProbeState)
  float updates;          // how many that daylight is the mean of, up to kDayOld
  bool day;               // whether any probe knows of it
};
static const float kDayOld = 32;
RoomMean RoomOfProbes(uint ci, float3 world, float bright) {
  RoomMean mean = (RoomMean)0;
  const Cascade c = cascades[ci];
  const float3 lattice = world / c.spacing - float3(c.origin);
  const int3 base = int3(floor(lattice));
  const float3 g = lattice - float3(base);
  float3 along_by = 0, against_by = 0;
  float lit = 0, all = 0;
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, i >> 2);
    const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
    const uint index = IndexOfCell(c, cell);
    const ProbeState s = LoadState(index);
    if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
    const float3 near = select(corner == 1, g, 1 - g), to = world - (float3(cell) * c.spacing + s.offset);
    const float distance = length(to);
    const float sees = ProbeSees(SampleDistance(index, to / max(distance, 1e-4)), distance / c.spacing, 0.05);
    float weight = (near.x * near.y * near.z + 1e-4) * CrushWeight(sees);
    const uint made_of = Irradiance.Load(kTexelMoments + index * kMomentsBytes + kMeanCountsAt) >> 24;
    if (made_of == 0 || ProbeOutside(s.flags, bright)) {  // (0: it keeps no mean, kAdaptive off)
      weight *= kLastResort;
    } else {
      float3 along, against;
      BringsSides(index, along, against);
      const float3 along_weight = weight * select(corner == 0, 1.0, kRoomBehind),
                   against_weight = weight * select(corner == 1, 1.0, kRoomBehind);
      mean.along += along_weight * along;
      mean.against += against_weight * against;
      along_by += along_weight;
      against_by += against_weight;
      mean.updates += weight * min(float(made_of), kDayOld);
      lit += weight;
    }
    mean.rest += weight * s.rest;
    mean.lacks += weight * s.lacks;
    all += weight;
  }
  mean.day = lit > 0;
  if (mean.day) {
    mean.along /= along_by;
    mean.against /= against_by;
    mean.updates /= lit;
  }
  if (all > 0) {
    mean.rest /= all;
    mean.lacks /= all;
  }
  return mean;
}

// For every probe updated just now the cell whose low corner it stands at. What a room lacks is by the room, so the finest
// ring too has it from the second cascade, whose probes stand as far apart as a room is wide. And while a cell's probes
// are young, kDayYoung updates, their daylight counts with that of the next cascade's there, each by how many updates it
// is made of: right after a cut a few rays say how much comes in. And what they say scatters. The raise goes by one over
// it, which is too much in the mean, by about as much as it scatters (kDayScatter; Kalm's inn was a tenth too bright in
// the frames after a cut, 2026-12-28).
//   The first two cascades' cells are the bake's grid's too (bake_grid.h). One of the third takes the mean of eight of
// the coarse ones in it.
static const float kDayScatter = 0.4;

[numthreads(64, 1, 1)] void Rooms(uint3 id : SV_DispatchThreadID) {
  if (id.x >= updated || !ProbesWork()) return;
  uint ci, p;
  int3 cell;
  if (!UpdatedProbe(id.x, ci, p, cell)) return;
  const uint at = kRoomsAt + p * kRoomBytes;
  const float3 middle = (float3(cell) + 0.5) * cascades[ci].spacing;
  const float bright = DayBrightAt(middle + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, 0);
  const RoomMean own = RoomOfProbes(ci, middle, bright);
  if (!own.day) {  // (all of it in the rock, or none known yet: the cells next to it know, or the next ring's)
    State.Store4(at, uint4(0u, 0u, 0u, 0u));
    return;
  }
  float3 along = own.along, against = own.against;
  float rest = own.rest;
  RoomCell room = (RoomCell)0;
  room.lacks = own.lacks;
  const float young = saturate(1 - own.updates / kDayYoung);
  float made_of = max(own.updates, 1);
  if (ci + 1 < kCascades && (ci == 0 || young > 0.01)) {
    const RoomMean wide = RoomOfProbes(ci + 1, middle, bright);
    if (wide.day) {
      const float more = young > 0.01 ? clamp(wide.updates, 1.0, kDayYoung) * young : 0;
      const float by = more / (made_of + more);
      made_of += more;
      along = lerp(along, wide.along, by);
      against = lerp(against, wide.against, by);
      rest = lerp(rest, wide.rest, by);
      if (ci == 0) room.lacks = wide.lacks;
    }
  }
  const float scatters = 1 + kDayScatter / (made_of + 1);
  room.comes_along = along * scatters;
  room.comes_against = against * scatters;
  const uint points = ci < kGridLevels ? 1 : 8;
  [loop] for (uint i = 0; i < points; ++i) {
    const float3 off = points > 1 ? 0.5 * float3(i & 1, (i >> 1) & 1, i >> 2) - 0.25 : 0;
    uint2 word = 0;
    for (uint level = min(ci, kGridLevels - 1); level < kGridLevels; ++level)
      if (DayWord(level, int3(floor((middle + off * cascades[ci].spacing) / GridCellCm(level))), word)) break;
    RoomRaise(word, rest, 1.0 / float(points), room);
  }
  State.Store4(at, RoomPack(room, cell));
}

#elif PROBE_ASKED

// The probes that the picture needs known at once, for updates of their own after a cut (RecordUpdateAsked). A pixel of
// every 8 x 8, another in each frame, asks for eight of them; each that was not asked yet is listed.
//   The people in it take their light from some. A character's rays end after a metre (kCharReach), and what comes from
// past that the few probes there tell, for a whole arm or a door the same (far_light.hlsli): a cut that begins their light
// again leaves them with what their first rays happened to meet, and the leg was twice too bright for a third of a second.
// They ask for the probes round the place where a pixel's open rays end or one of them does.
//   And every surface in a room has the day raised by what the probes round its cells know of it (room_cells.hlsli). A
// cut's one update has a ray or two to a window from there, and for half a second patches of the walls were one and a
// half times too bright or too dark. Those are asked for until they know the day by kDaySure updates.
//   With `updated` 0: the marks and the count cleared, 16 bytes a thread.
static const uint kDaySure = 64;
void AskFor(Cascade c, int3 base, uint sure) {
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, i >> 2);
    const uint p = IndexOfCell(c, c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1)), bit = 1u << (p & 31);
    if ((Irradiance.Load(kTexelMoments + p * kMomentsBytes + kMeanCountsAt) >> 24) >= sure) continue;
    uint was, n;
    State.InterlockedOr(kAskedMarksAt + (p >> 5) * 4, bit, was);
    if ((was & bit) != 0) continue;
    const ProbeState probe = LoadState(p);
    if ((probe.flags & kActive) == 0 && probe.updates >= kRelocateUpdates) continue;  // in geometry, and stays there
    State.InterlockedAdd(kAskedAt, 1u, n);
    if (n < kAskedMost) State.Store(kAskedListAt + n * 4, p);
  }
}
void AskForRoom(float3 world, float3 normal, uint state) {
  uint ring = 0;
  while (ring < kGridLevels && !(RoomReach(ring, world) > 0.5)) ++ring;
  if (ring == kGridLevels || !DayGrid() || !(DayMostRaise().x > 1)) return;
  const float x = Random(state), y = Random(state), z = Random(state);
  const int3 cell = RoomCellAt(ring, world, normal, float3(x, y, z));
  uint2 word = 0;
  if (!DayWord(ring, cell, word) || !GridBaked(word)) return;
  if (!(RaisedWithin(GridLevel(word, normal), DayBright(word)) > 0.01)) return;
  AskFor(cascades[ring], cell - cascades[ring].origin, kDaySure);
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
  AskForRoom(s.surface - pre, s.normal, h);
  if (!IsBody(uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u) && DynamicSurfaceKind(s.surface) != 2u) return;
  const float3 way = (h & 64u) != 0 ? s.normal * (2.0 / 3.0) : RayDirectionWhite(s, pixel, frame, 0u);
  const float3 world = s.surface + way * kCharReach - pre;
  uint ci = 0;
  while (ci < kCascades && CascadeEdge(cascades[ci], world) < 0.5) ++ci;
  if (ci == kCascades) return;
  AskFor(cascades[ci], int3(floor(world / cascades[ci].spacing)) - cascades[ci].origin, ~0u);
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

// The RR form of our ambient light ("Every effect as NVIDIA intends", docs/plan.md, stage 6; NVIDIA's Ray
// Reconstruction guide, docs/recon.md): each pixel's own rays a frame, rays_and_frame's low 16 bits of them, cosine-
// weighted round its shading normal (mirrored above the geometric surface) by white noise a pixel, frame and ray
// (surface_rays.hlsli, RayDirectionWhite), GATHER_HITS traced hits and the probes' cascades past them (GatherRay, as the
// screen probes' rays take it), no tile of pixels sharing them and no history: Ray Reconstruction denoises it. With
// cosine-weighted rays a ray's light is a sample of E / pi itself. B = PreExposure x their mean with our marker (the
// composite clone: their rays see the occlusion, so no AO on it), or float4(E / pi, 1) added into Out
// (ACCUMULATE, the tests').
#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#include "pixel_lists.hlsli"
#if !GATHER_TAG
// A detail pixel (session 58: a palm's leaflets, rivets' rims, a wall's bevelled corner glowed in game; with Ray
// Reconstruction off they did not: RR keeps a rare bright sample where no neighbour shares the pixel's orientation):
// a neighbour's shading normal off its own by more than `normal_cos` allows (0.8: ~37 degrees), or its depth more than
// 5% away (tested directly in reverse-Z without unprojecting neighbours).
bool DetailPixel(uint2 pixel, float device_z, float3 n, float3 to_camera, float normal_cos) {
  const int2 lo = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const int2 hi = lo + int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy) - 1;
  const float3 v = normalize(to_camera);
  [unroll] for (uint k = 0; k < 4; ++k) {
    const int2 q = clamp(int2(pixel) + int2(k == 0 ? 1 : k == 1 ? -1 : 0, k == 2 ? 1 : k == 3 ? -1 : 0), lo, hi);
    const float z = Depth.Load(int3(q, 0));
    if (!(z > 0)) return true;  // beside the sky
    if (device_z - z > 0.05 * z) return true;  // foreground silhouette only (reverse-Z: don't outline flat background behind poles/characters)
    if (dot(SeenNormal(normalize(GBufferA.Load(int3(q, 0)).xyz * 2 - 1), v), n) < normal_cos) return true;
  }
  return false;
}
#endif
// What the camera sees at a pixel (DynamicSurfaceKind's: 0 the environment, 1 a prop, 2 a character); samples_pitch bit 7
// (tests, hair_kind=1; the hair sparkles of 2026-12-06): a hair pixel (G-buffer B's shading model) where our scene's
// camera ray finds nothing of ours taken as a character's.
uint PixelSurfaceKind(SurfaceRays s) {
  const uint kind = DynamicSurfaceKind(s.surface);
  return kind == 0 && s.hair ? 2u : kind;
}
[numthreads(8, 8, 1)] void PixelLight(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  bool valid = id.x < rect_size.x && id.y < rect_size.y && ProbesWork();
  float device_z = 0;
  if (valid) {
    device_z = Depth.Load(int3(pixel, 0));
    valid = device_z > 0;  // not the sky
  }
#if GATHER_TAG || ACCUMULATE
  if (!valid) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = BounceSky();
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  float reach = 0;
#if !GATHER_TAG
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  uint shown = 0;
  if (character_rays > 0 || reach_code > 0) {
    const uint kind = PixelSurfaceKind(s);
    const bool character = characters_only ? kind == 2 : kind != 0;
    const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
    shown = character ? 1 : detail_on && DetailPixel(pixel, device_z, s.normal, to_camera, normal_cos) ? 2 : 0;
    if (shown != 0) {
      if (character_rays > 0) rays = character_rays;
      if (character && reach_code > 0) reach = 25.0 * float(1u << (reach_code - 1));
    }
  }
#endif
#else
  // Game form (NO_REACH=1): classify character & detail pixels and compact them into kPixelListAt for PixelLightExtra
  // (detail from the front, characters from the back) so pass 1 runs pure 1-ray environment warps and pass 2 runs pure
  // 2-ray detail warps and pure 4-ray character warps with zero mixed-ray divergence. rays_and_frame bit 7 (build 54):
  // the characters alone take the characters' form, a prop's pixels the environment's: RR keeps the history of what
  // stands still.
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  const bool split = (character_rays > 1 || reach_code > 0) && (samples_pitch & 2u) == 0;
  uint channel = 0;
  uint shown = 0;
  bool defer = false, fine = false;
  const bool by_model = (out_pitch & kSplitSkin) != 0;
  uint surface_depth = 0;
  SurfaceRays s = (SurfaceRays)0;
  if (valid) {
    if ((diag & 48u) != 0) {
      const float4 bake = EnvironmentIrradianceB[pixel];
      EnvironmentIrradianceB[pixel] = float4((diag & 32u) != 0 ? float3(0, 0, 0) : bake.rgb, 2);
      valid = false;
    } else {
      s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
      if (character_rays > 0 || reach_code > 0) {
        const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;
        fine = by_model && FineDiffuse(model);
        const bool actor = by_model && (fine || s.hair);
        // Shared depth reports the actual ray even where skin is missing
        // from the scene. A material hint only selects the diffuse budget.
        const uint kind = actor && (out_pitch & kSharedDepth) == 0 ? 2u : PixelSurfaceKind(s);
        const bool character = actor || (characters_only ? kind == 2 : kind != 0);
        surface_depth = asuint(device_z) | (kind != 0 ? 0x80000000u : 0u);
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
  // The depth test is repeated at SSR, where the game may bind a different
  // depth texture. Zero covers holes in the bake and all skipped pixels.
  if ((out_pitch & kSharedDepth) != 0 && all(id.xy < rect_size)) {
    const uint hit = kSpecListOffset + kSpecHitOffset * (rect_size.x * rect_size.y);
    Out.Store(hit + (id.y * rect_size.x + id.x) * 4, surface_depth);
  }
  if (split) {
    // No detail pixels with the cache. Hair and clothing take the
    // front of the list, skin and eyes the back. Both use channel 1.
    const bool back = by_model ? fine : channel != 0;
    const bool defer_detail = defer && !back;
    const bool defer_char = defer && back;
    const uint d_lanes = WaveActiveCountBits(defer_detail), d_before = WavePrefixCountBits(defer_detail);
    uint d_base = 0;
    if (WaveIsFirstLane() && d_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt, d_lanes, d_base);
    d_base = WaveReadLaneFirst(d_base);
    if (defer_detail) WorkBuf.Store(kPixelListAt + (d_base + d_before) * 4, id.x | (id.y << 15) | (channel << 30));
    const uint c_lanes = WaveActiveCountBits(defer_char), c_before = WavePrefixCountBits(defer_char);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (defer_char) {
      const uint max_pixels = rect_size.x * rect_size.y;
      WorkBuf.Store(kPixelListAt + (max_pixels - 1u - (c_base + c_before)) * 4,
                         id.x | (id.y << 15) | (1u << 30));
    }
  }
  if (!valid || defer) return;
  const float3 sky = BounceSky();
  const float reach = 0;
#endif
  const float3 ray_origin = SafeRayOrigin(s);
#if ACCUMULATE
  const float emissive_cap = 0;  // (the tests' references have none of what glows)
#else
  const float emissive_cap = 8;  // nits, as path_indirect.hlsl's
#endif
  const RoomAt room = RoomRound(s.surface, s.normal);
  DayShow(room);
  float3 sum = 0;
  float fill_open = 0;
  for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
#if GATHER_TAG
    sum += GatherRay(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, reach);
#else
    float first_t;
    float3 first_normal;
    // The first hop: the environment alone, or (details bit 26) the characters and props too, which then shade what
    // they stand on (their contact).
    sum += GatherRayAt(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, first_t,
                       first_normal, (samples_pitch & 0x4000000u) != 0 ? kStatic | kDynamic : kStatic, true, reach,
                       diag & 15u, false, emissive_cap);
    fill_open += FillOpen(first_t);
#endif
  }
  float3 irradiance = sum / rays;
#if !GATHER_TAG && !ACCUMULATE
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
  EnvironmentIrradianceB[pixel] =
      ShownDiffuse(EnvironmentIrradianceB[pixel], irradiance * pre_exposure, room, fill_open / rays,
                   GBufferB.Load(int3(pixel, 0)).a, pixel, frame);
#endif
}

#elif PROBE_PIXEL_BEGIN

#include "pixel_lists.hlsli"
// The lists' counts, and the glow samples' counts (glow_shared.h) cleared under the frame's mark.
[numthreads(256, 1, 1)] void PixelBegin(uint lane : SV_GroupIndex) {
  if (lane == 0) {
    WorkBuf.Store4(kPixelListCountAt, uint4(0, 0, 0, 0));
    WorkBuf.Store4(kGlowSeenAt, uint4(0x10000u | (rays_and_frame >> 16), glow_count, 0, 0));
  }
  const uint per = min(glow_count, uint(FF7RT_GLOW_MAX_LIGHTS)) * 3u;  // (the given lights' counts in a copy)
  for (uint i = lane; i < per * FF7RT_GLOW_SEEN_STRIPES; i += 256u) {
    const uint copy = i / per;
    WorkBuf.Store(kGlowSeenAt + 16 + (copy * FF7RT_GLOW_MAX_LIGHTS * 3u + (i - copy * per)) * 4, 0u);
  }
}

#elif PROBE_PIXEL_EXTRA

#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#include "pixel_lists.hlsli"
#if GATHER_CACHED
#include "far_light.hlsli"
#endif
// Compacted pass 2 of PixelLight. Pack the two sample rates from opposite
// ends of the list, with at most one wave straddling the boundary.
[numthreads(64, 1, 1)] void PixelLightExtra(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint max_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64 + lane;
  const uint2 counts = WorkBuf.Load2(kPixelListCountAt);
  const uint detail_count = min(counts.x, max_pixels);
  const uint total = min(detail_count + counts.y, max_pixels);
  if (idx >= total) return;
  const uint slot = idx < detail_count ? idx : (max_pixels - 1u - (idx - detail_count));
  const uint packed = WorkBuf.Load(kPixelListAt + slot * 4);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const uint channel = (packed >> 30) & 1u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const float device_z = Depth.Load(int3(pixel, 0));
  SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
#if GATHER_CACHED
  if (channel != 0) s = CharacterRays(s, pixel, normal_bias, normal_scale);
#endif
  const float3 sky = BounceSky();
  const uint frame = rays_and_frame >> 16;
  const uint character_rays = (rays_and_frame >> 8) & 15u, reach_code = (rays_and_frame >> 12) & 7u;
#if GATHER_CACHED
  const uint rays = (idx < detail_count ? character_rays / 2 : character_rays) << ((out_pitch & kWarmCharacters) != 0 ? 1u : 0u);
#else
  const uint detail_rays = (samples_pitch >> 2) & 15u;
  const uint rays = channel == 0 && detail_rays > 0 ? detail_rays
                  : character_rays > 0              ? character_rays
                                                    : max(rays_and_frame & 0x7Fu, 1u);
#endif
  // Only moving characters (channel != 0) use reach=100 cm cascade far-field; static detail pixels share the
  // environment's reach=0 integrator so edges/rivets/poles never pick up the cascades' +33-73% indoor bias or outline
  // adjacent walls/floors.
  const float reach = channel != 0 && reach_code > 0 ? 25.0 * float(1u << (reach_code - 1)) : 0;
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
  float fill_open = 0;  // the mean of FillOpen over the pixel's directions
  const float material = GBufferB.Load(int3(pixel, 0)).a;
  const RoomAt room = RoomRound(s.surface, s.normal);
  DayShow(room);
#if GATHER_CACHED
  // Trace the actual open and blocked directions in one pass. Use the path
  // integrator's cache for static hits. A moving wall can stand beyond the
  // static probes' one-metre lookup point. Check that segment in the same
  // visibility query.
  const uint start = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu)));
  const float moving_reach = contact ? kMovingReach : 0;
  const uint model = uint(round(material * 255.0)) & 15u;
  NoteMarks(material, channel != 0);
  const bool body = channel != 0 && BodyPixel(int2(pixel), model);
  const float own_hair = HairOrFur(model, body) ? kOwnHair : 0.0;
  // The characters' light past their reach, for all the open rays at once (far_light.hlsli).
  bool at_once = reach > 0 && rays <= 32u;
  uint state = start;
  OpenWays ways = NoWays(rays);
  FarLight far_light = (FarLight)0;
  [loop] for (uint look = 0; look < 2; ++look) {
    [loop] for (uint i = 0; i < rays; ++i) {
      const float3 direction = RayDirectionNet(s, pixel, frame, i, firstbithigh(rays));
      float t;
      irradiance += GatherRaySharcFast(ray_origin, direction, sky, state, t, first_mask, true, 5.0, false,
                                       reach, moving_reach, body, at_once, own_hair);
      AddWay(ways, i, direction);
      fill_open += FillOpen(t);
    }
    if (!at_once || ways.open == 0 || FarLightAt(s, ray_origin, reach, ways, far_light)) break;
    // No probe there knows it yet: the rays once more, each on to what it meets.
    at_once = false;
    state = start;
    irradiance = 0;
    fill_open = 0;
  }
  irradiance /= rays;
  fill_open /= rays;
  if (at_once && ways.open != 0) {
    float3 far, unused;
    FarLightOn(s, pixel, frame, true, ray_origin, far_light, ways, false, model, state, far, unused);
    irradiance += far;
  }
#else
  if (far_average) {
    // Build 49 (the characters' contact: a body closes many of its own directions). The light is the open share times
    // the far field's mean over the open directions plus the closed share times what the closed ones meet, each part
    // estimated apart: n directions (details bits 28-31 over 4; 0: 2m) over the hemisphere (RayDirectionStratified's
    // lattice) ask whether they are open within the reach (any-hit rays, cheap beside the far field's exact lookups),
    // which gives both shares; then up to m of the open ones look up the far field, and up to `rays` of the closed ones
    // are traced for what they meet, each picked systematically through its kind from a random start. The same
    // expectation as build 41's (m directions, a fixed `rays` of them traced), whose closed share came from whether
    // those few met something: with the contact, the light's noise on skin doubled.
    const uint m = min(max(far_samples, rays), 60u);
    // Bits 28-31: n / 4 (0: 2m), at most 60 (RayDirectionStratified's lattices).
    const uint n = min(max((samples_pitch >> 28) != 0 ? (samples_pitch >> 28) * 4u : 2 * m, m), 60u);
    uint4 closed_bits = 0;
    uint closed = 0;
    [loop] for (uint j = 0; j < n; ++j) {
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      if (!FirstHopOpen(ray_origin, direction, reach, first_mask)) {
        closed_bits[j >> 5] |= 1u << (j & 31u);
        ++closed;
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
    float3 near_sum = 0;
    float near_open = 0;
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
      near_sum += GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, first_mask, true,
                              reach, diag & 15u);
      g_far_elsewhere = false;
      g_dynamic_ends = false;
      near_open += FillOpen(first_t);
    }
    const float shut = float(closed) / float(n);
    irradiance = (looked > 0 ? far_sum / float(looked) : 0) * (1 - shut) +
                 (traced > 0 ? near_sum / float(traced) : 0) * shut;
    fill_open = 1 - shut + (traced > 0 ? near_open / float(traced) : 0) * shut;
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
      fill_open += FillOpen(first_t);
    }
    irradiance /= rays;
    fill_open /= rays;
  }
#endif
  EnvironmentIrradianceB[pixel] =
      ShownDiffuse(EnvironmentIrradianceB[pixel], irradiance * pre_exposure, room, fill_open, material, pixel, frame);
}

#elif MOVING_UPDATE

// The light of the cells that this frame's rays asked for on what moves (moving_cells.hlsli), for the next frame's.
static const float kMovingGlow = 8;  // nits: the most of what glows on the environment that a ray takes from it

// What a ray from such a cell brings back, as the second hop of GatherRaySharcFast's rays: the light the bounce cache has
// on the environment, else the probes' (on another moving thing kHemmedIn of it), or the sky. `free`: how much of it is
// not the day's (nits).
float3 MovingOnward(float3 origin, float3 direction, DayAt here, float3 pre, inout uint state, out float free) {
  free = 0;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0;
  ray.TMax = max_distance;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic | kDynamic, ray);
  q.Proceed();
  if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
    const float3 sky = BounceSky();
    return sky_on != 0 ? SkyShare(direction) * sky * DaySky(here, 1, direction, sky) : 0;
  }
  const bool env_hit = q.CommittedInstanceIndex() < environment_instances;
  if (env_hit && !q.CommittedTriangleFrontFace()) return 0;
  const float t = q.CommittedRayT();
  const float3 hit = origin + direction * t, normal = HitNormal(q, direction);
  float3 base;
  float metal;
  const float3 albedo = HitMaterialFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                        q.CommittedTriangleBarycentrics(), base, metal);
  const DayAt there = DayPlace(hit, DayMet(normal, direction, t), state);
  float3 light = 0, glow = 0;
  g_day = 0;
  if (!env_hit || !BounceCacheOn() || !BounceLight(hit, normal, state, light, glow, false)) {
    if (!ProbesIrradianceFast(hit - pre, normal, -direction, state, light, DayBright(there.cell))) g_day = 0;
  }
  const float day = g_day;
  light *= (albedo + base * (metal * 0.65)) * (env_hit ? 1.0 : kHemmedIn);
  glow = ClampEmissive(glow, kMovingGlow);
  free = Luminance(light) * (1 - day) + Luminance(glow);
  return light * DayThrough(here, 1, direction, Luminance(light), day) + glow;
}

[numthreads(64, 1, 1)] void MovingUpdate(uint id : SV_DispatchThreadID) {
  const uint count = min(State.Load(kMovingCountAt), kMovingSlots);
  if (!ProbesWork() || id >= count) return;
  const uint slot = State.Load(kMovingListAt + id * 4);
  float before_free;
  const float4 before = BounceUnpack(State.Load2(kMovingLightAt + slot * 8), before_free);
  const uint parts = (count + kMovingMost - 1) / kMovingMost;
  if (before.w > kMovingPrior && (slot + BounceClock()) % parts != 0) return;  // another frame's
  const uint4 p = State.Load4(kMovingPointsAt + slot * 16);
  const float3 hit = asfloat(p.xyz);  // (translated world: this frame's hit in this frame's scene)
  bool strand;
  const float3 normal = MovingSideOf(p.w, strand);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float lift = HitLift(hit, ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz, !strand);
  const float3 at = hit + normal * lift;
  const uint mask = kStatic | kDynamic;
  uint state = Hash(slot * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0x3D4Du));
  float3 t, b;
  Basis(normal, t, b);
  const DayAt place = DayPlace(hit, 0.75 * normal, state);
  float3 sun = SunToward(place, normal);
  if (any(sun > 0) && !SunSeen(at, normal, 0.0, mask)) sun = 0;
  if (any(sun > 0)) sun *= SunOnMoving(hit);
  if (any(sun > 0)) sun *= DaySun(place, normal, Luminance(kNeutralAlbedo * sun));
  float3 rest = 0;
  float free = 0;  // what is not the day's
  [loop] for (uint i = 0; i < kMovingRays; ++i) {
    float3 lights = LampsOverPiStochastic(hit, normal, lift, mask, pre, state);
    lights += GlowsOverPi(hit, normal, at, mask, pre, true, state);
    const float u = (i + Random(state)) / kMovingRays, v = 2 * kPi * Random(state);
    float onward_free;
    const float3 onward =
        MovingOnward(at, normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal), place,
                     pre, state, onward_free);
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
  if (id >= kMovingSlots) return;
  State.Store(kMovingKeysAt + id * 4, 0);
  State.Store(kMovingAskedAt + id * 4, 0);
  State.Store2(kMovingLightAt + id * 8, uint2(0, 0));
}

#elif BOUNCE_BEGIN

// The list's count cleared; the cache's clock on by a frame where our scene fits the view (build 62: in the pause menu
// it stands still, so no cell ages there), and whether that frame is the first of another shot; the frame's health block
// stamped and cleared (probes_common.hlsli).
[numthreads(1, 1, 1)] void BounceBegin() {
  State.Store(kBounceCountAt, 0);
  State.Store(kMovingCountAt, 0);
  if (ProbesWork()) {
    const uint shots = responsive >> kShotShift;
    State.Store(kBounceAnewAt, State.Load(kBounceShotAt) != shots ? 1 : 0);
    State.Store(kBounceShotAt, shots);
    State.Store(kBounceClockAt, State.Load(kBounceClockAt) + 1);
  }
  State.Store4(kHealthAt, uint4(0x10000u | BounceFrame(), 0, 0, 0));
  [unroll] for (uint at = 16; at < kHealthFields * 4; at += 16) State.Store4(kHealthAt + at, uint4(0, 0, 0, 0));
}

#elif BOUNCE_LIST

// Each slot: its last update taken as its light and the slot listed for this frame's where a ray asked for it in
// kBounceKeepFrames of the cache's clock; kept as it is, unlisted, until kBounceForgetFrames, and freed (with its
// light) after. In the first frame of another shot the light goes of every cell that the lamps it changed can reach (by
// the widest cascade's cells; what glows there stays). Where our scene does not fit the view, nothing (build 62: an
// update's rays would meet what the game shows there, the pause menu's stage; build 61's rule, the game's frame count,
// kept for the tests, ran it there too).
[numthreads(64, 1, 1)] void BounceList(uint id : SV_DispatchThreadID) {
  bool live = false;
  const bool work = ProbesWork() || (bounce_flags & kBounceAgeByFrame) != 0;
  if (work && id < kBounceSlots && State.Load(kBounceKeysAt + id * 4) != 0) {
    const uint idle = (BounceClock() - State.Load(kBounceAskedAt + id * 4)) & 0xFFFFu;
    if (idle > ((bounce_flags & kBounceForgetSoon) != 0 ? kBounceKeepFrames : kBounceForgetFrames)) {
      State.Store(kBounceKeysAt + id * 4, 0);
      State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
      State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
      State.Store2(kBounceEmissiveAt + id * 8, uint2(0, 0));
    } else {
      live = idle <= kBounceKeepFrames;
      const Cascade wide = cascades[kCascades - 1];
      if (State.Load(kBounceAnewAt) != 0 &&
          InPart(wide, int3(floor(asfloat(State.Load3(kBouncePointsAt + id * 16)) / wide.spacing)))) {
        State.Store2(kBounceLightAt + id * 8, uint2(0, 0));
        State.Store2(kBounceNextAt + id * 8, uint2(0, 0));
      } else if (live) {
        State.Store2(kBounceLightAt + id * 8, State.Load2(kBounceNextAt + id * 8));
      }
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
// writes, but a new cell's first); its light at that hit is an estimate of the cell's light (the cosine-weighted
// mean radiance arriving: irradiance over pi, the cascades' `bounced`), mixed into the cell's next light. A new
// cell's first light goes into its light too: the pixels meet it this frame, not the next (docs/plan.md, "Fresh
// history": a cleared cache's pixels took the cascades two frames, and Ray Reconstruction kept them in its
// history; another cell's ray this frame meets it or meets a cell not yet lit, either a cell's light). Where a cut had
// it begin again, several rays: a second's worth of a mean is gone, and the pixels round a cell share its noise.
[numthreads(64, 1, 1)] void BounceUpdate(uint id : SV_DispatchThreadID) {
  if (id >= State.Load(kBounceCountAt) || Fit.Load(0) != 0) return;
  const uint slot = State.Load(kBounceListAt + id * 4);
  const uint4 p = State.Load4(kBouncePointsAt + slot * 16);
  const float3 normal = BounceUnoct(p.w);
  const float3 at = asfloat(p.xyz) + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float bias = normal_bias + normal_scale * length(at - camera);
  uint state = Hash(slot * 0x9E3779B9u ^ Hash(BounceFrame() * 0x85EBCA6Bu ^ 0xB0C3u));
  float3 t, b;
  Basis(normal, t, b);
  float first_t;
  float3 first_normal;
  const float3 bounce_origin = WallSafeOrigin(at, normal, bias);
  g_day_from = normal;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float before_free;
  const float4 before = BounceUnpack(State.Load2(kBounceLightAt + slot * 8), before_free);
  const uint samples = before.w > 0 || State.Load(kBounceAnewAt) == 0 ? 1 : kBounceAnewSamples;
  float3 estimate = 0, direct, lamps, glows, bounced;
  float free = 0;  // what is not the day's
  [loop] for (uint i = 0; i < samples; ++i) {
    const float u = Random(state), v = 2 * kPi * Random(state);
    const float3 direction = normalize(sqrt(u) * cos(v) * t + sqrt(u) * sin(v) * b + sqrt(max(0.0, 1 - u)) * normal);
    // Direct incoming irradiance (sun + lamps, / pi) at this cell's thin-wall-safe surface origin, plus multi-bounce
    // irradiance arriving over the cosine hemisphere (reading SHaRC at its hit -> full infinite-bounce rendering eq.).
    const DayAt place = DayPlace(at, 0.75 * normal, state);
    direct = SunToward(place, normal);
    if (any(direct > 0) && !SunSeen(bounce_origin, normal, 0.0, kStatic)) direct = 0;
    if (any(direct > 0)) direct *= DaySun(place, normal, Luminance(kNeutralAlbedo * direct));
    // The lamps' and the glow lights' light at the cell's point, their shadow rays from the lifted origin (WallSafeOrigin
    // lifts along the normal alone). Taken at the lifted origin, 2 cm and more nearer a lamp over the surface, the deck's
    // light was over the reference by the lamps' falloff (session 114: +5% at the median tile, +18% at the 90th; +3% and
    // +12% taken here).
    const float lift = dot(bounce_origin - at, normal);
    lamps = LampsOverPiStochastic(at, normal, lift, kStatic, pre, state);
    glows = GlowsOverPi(at, normal, bounce_origin, kStatic, pre, true, state);  // stage 7 item 6
    if (DayPart() != 0) {  // (a test's picture)
      direct *= DayKeeps(1, 1);
      lamps *= DayKeeps(0, 1);
    }
    direct += lamps + glows;
    free += Luminance(lamps + glows);
    bounced = 0;
    if ((probe_flags & kOneBounce) == 0) {
      bounced = GatherRayAt(bounce_origin, 0, direction, 1, BounceSky(), state, first_t, first_normal, kStatic, true, 0.0,
                            0u, false, 30.0);
      free += g_gathered_free * DayKeeps(0, 1);
    }
    estimate += direct + bounced;
  }
  estimate /= samples;
  free /= samples;
  const float n = min(max(before.w, 0) + samples, kBounceMaxSamples), share = samples / n;
  const float3 light = clamp(lerp(before.rgb, estimate, share), 0, 60000);
  const float whole = Luminance(light);
  free = lerp(before_free * Luminance(before.rgb), free, share) / max(whole, 1e-9);
  const bool sound = all(isfinite(light)) && isfinite(free);
  const uint2 packed = BouncePack(float4(sound ? light : before.rgb, n), sound ? saturate(free) : before_free, Random(state));
  HealthCount(kHealthCells, true);
  HealthCount(kHealthUnfinite, !all(isfinite(estimate)));
  HealthCount(kHealthCellsJumped, before.w > 0 && Luminance(light) > 8 * Luminance(before.rgb) + 1);
  HealthMost(kHealthCellMost, Luminance(light));
  HealthMost(kHealthDirectMost, Luminance(direct));
  HealthMost(kHealthLampsMost, Luminance(lamps));
  HealthMost(kHealthGlowsMost, Luminance(glows));
  HealthMost(kHealthBouncedMost, Luminance(bounced));
  State.Store2(kBounceNextAt + slot * 8, packed);
  if (!(before.w > 0)) State.Store2(kBounceLightAt + slot * 8, packed);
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
  const float3 to_cam = cam - surface;
  const float dist = length(to_cam);
  const float3 to_cam_dir = to_cam / max(dist, 1e-3);
  const float3 n_raw = GBufferA.Load(int3(pixel, 0)).xyz * 2.0 - 1.0;
  float3 normal;
  if (model == 0u || dot(n_raw, n_raw) < 0.04) {
    // Unlit neon signs, Mako pools, and LED strips have no lit GBufferA normal: reconstruct from depth.
    normal = GeometricNormal(int2(pixel), device_z, surface, to_cam_dir, to_cam);
  } else {
    normal = SeenNormal(normalize(n_raw), to_cam_dir);
  }
  const float3 world = OverOurs(int2(pixel), surface, normal) - pre;  // (where our scene's rays will meet it)
  uint bucket;
  const uint key = BounceKey(world, normal, dist, float2(0.5, 0.5), bucket);

  const uint cur_tag = 0x8000u | (f & 0x7FFFu);
  HealthCount(kHealthVisited, true);
  HealthCount(kHealthInjected, em_lum > 0.15);
  HealthCount(kHealthInjectedCapped, em_lum > 80.0);
  HealthMost(kHealthEmissionMost, em_lum);
  if (em_lum > 0.15) {
    // Skip standing-still dynamic characters/props (only ~0.2-0.4% of pixels reach here); their emissive is already
    // tracked per-section by SampleEmissiveUavCS so glowing Materia/weapons never stamp ghost glow into static world cells.
    if (DynamicSurfaceKind(surface) != 0u) return;
    if (em_lum > 80.0) em *= 80.0 / em_lum;
    bool found;
    const uint slot = BounceSlot(bucket, key, world, normal, found);
    if (slot == ~0u) return;
    const uint clock = BounceClock();
    if (State.Load(kBounceAskedAt + slot * 4) != clock) State.Store(kBounceAskedAt + slot * 4, clock);
    const uint2 prev_raw = State.Load2(kBounceEmissiveAt + slot * 8);
    const uint prev_tag = prev_raw.y >> 16;
    const float3 prev_rgb = prev_tag != 0u ? float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y)) : 0;
    // Energy-conserving exponential area average (never max-inflating 2 cm bulbs into 16 cm 400-nit light blocks).
    const float3 next_em = prev_tag == 0u ? em * 0.25 : lerp(prev_rgb, em, 0.20);
    State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(all(isfinite(next_em)) ? next_em : prev_rgb, cur_tag));
  } else {
    // Non-emissive pixel: lookup-only (never claim new slots). Gently average dark border pixels in so tiny bulbs stay
    // energy-conserving while large neon/Mako surfaces stay vivid and shut-off lights fade cleanly to zero.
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
    const float3 prev_rgb = float3(f16tof32(prev_raw.x), f16tof32(prev_raw.x >> 16), f16tof32(prev_raw.y));
    const uint age = (f - (prev_tag & 0x7FFFu)) & 0x7FFFu;
    const float decay = (age >= 2u && age < 0x4000u) ? 0.75 : 0.90;
    const float3 next_em = prev_rgb * decay;
    if (dot(next_em, float3(0.2126, 0.7152, 0.0722)) < 0.05) {
      State.Store2(kBounceEmissiveAt + slot * 8, uint2(0, 0));
    } else {
      State.Store2(kBounceEmissiveAt + slot * 8, BouncePackEmissive(next_em, prev_tag));
    }
  }
}

#endif

#endif
