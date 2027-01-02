// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

// The light a ray from a surface brings back, the cascades for every bounce after the last traced one (probes.hlsl's
// Gather, screen_probes.hlsl's Trace; docs/plan.md, stage 5, "Screen probes"): into the environment alone; at a front
// face (a masked surface's back counts as one) its albedo x (the sun through a shadow ray + the lamps), and at the
// `hits`-th traced hit its albedo x the cascades' irradiance there too; between traced hits on, cosine-weighted off
// the hit's normal, the albedo the path's weight (as the reference's paths); an opaque back face ends it (inside
// geometry: no light); a miss sees the sky (`sky`: Level's colour).
// `first_t`: the first traced hit's distance (cm), -1 at a miss of the first ray. The reflections' first ray:
// `first_mask` the instances it sees (theirs: characters and props too; a character's or prop's back face is taken as
// a front, the environment's winding test not speaking for them), and `first_sky` false brings back nothing where it
// reaches the sky (they leave that sky to the composite's reflection captures).
#if GATHER_TAG
// Tests only (probes_test --pixel-tag): the ray's largest term (0 the sun at a hit, 1 the lamps at a hit, 2 the sky at
// a miss, 3 the cascades past the last hit), its luminance, the hit it came at, and for the lamps the brightest lamp's
// distance from that hit (cm).
static uint g_tag_kind = 0, g_tag_hop = 0;
static float g_tag_value = 0, g_tag_d = 0;
void TagTerm(uint kind, uint hop, float3 term, float d) {
  const float v = dot(term, float3(0.2126, 0.7152, 0.0722));
  if (v > g_tag_value) {
    g_tag_value = v;
    g_tag_kind = kind;
    g_tag_hop = hop;
    g_tag_d = d;
  }
}
#endif
// The start of a surface's rays: pull slightly toward the camera first (always inside the room and clear of our own
// flipped two-sided foliage at s.surface), then lift along s.geometric clamped short of any opaque front-facing wall
// from TMin = 0 so even 1-3 mm rivet/bevel edges cannot poke through an adjacent single-sided wall (sessions 61-62).
// `met`: the lift met such a wall.
float3 SafeRayOrigin(SurfaceRays s, out bool met) {
  const float3 cam_dir = (ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface) / max(s.distance, 1e-3);
  const float3 base = s.over + cam_dir * min(0.5, 0.25 * s.bias);
  RayDesc lift;
  lift.Origin = base;
  lift.Direction = s.geometric;
  lift.TMin = 0;
  lift.TMax = s.bias;
  float wall;
  met = FrontFaceOn(lift, wall);
  return base + s.geometric * (met ? 0.5 * wall : s.bias);
}

float3 SafeRayOrigin(SurfaceRays s) {
  bool met;
  return SafeRayOrigin(s, met);
}

// What the camera sees through (docs/plan.md, stage 7 item 5). Our scene holds things the game's picture does not
// show over a surface it does show: a face the game culls (Kalm's paving has a second sheet 2 cm over the first with
// some of its triangles flipped), plants and litter it does not draw at that distance or cuts out with a mask we do
// not hold. The rays of the ground under them started beneath them and every one ended on them: no light and no
// floor, a black band along Kalm's flower bed (1.3% of the view's pixels under a tenth of the reference's light).
//   SeenThroughOrigin: a start over whatever of our scene the camera's own ray crosses within SEEN_THROUGH_BAND (in
//   s.bias) over the surface; false where it crosses nothing. The surface is lifted in place, by the crossing's
//   height and kSeenThroughClear cm: carried along the camera's ray it would slide tens of centimetres at a grazing
//   view, and through a wall the camera looks through from behind. Only where the place over the surface is itself
//   inside what the ray crossed from its front (the ground under a mound) the start is taken toward the crossing, as
//   far as that is open. Past the crossing SafeRayOrigin's lift for the rest of s.bias.
//   Asked for every pixel it cost 0.10 ms (Kalm) to 0.45 ms (The Hold's bar) a frame at 1080p, so it is asked where
//   something says the surface is covered (path_indirect.hlsl):
//   OpenRayOrigin, a pixel's start: where SafeRayOrigin's lift met a face within s.bias (a sheet over the surface that
//   faces it, Kalm's; or a real wall a finger off, where the camera's ray crosses nothing).
//   SeenThroughSuspect, after a ray: its first hit the environment's own opaque surface (a gather's g_first_face)
//   within the band over the surface's plane, where whatever covers the surface is (inside a mound every ray ends on
//   its back); the ray is then traced again from the start found.
#ifndef SEEN_THROUGH_BAND
#define SEEN_THROUGH_BAND 2.0
#endif
#ifndef SEEN_THROUGH_FACES
#define SEEN_THROUGH_FACES 1  // the least g_first_face that is suspect (tests: 2, back faces alone)
#endif
static const float kSeenThroughClear = 0.1;
// A gather's first hit: 0 not the environment's opaque surface (nothing, a character, a cut-out's kept texel), 1 its
// front, 2 its back.
static uint g_first_face = 0;

bool SeenThroughSuspect(SurfaceRays s, float3 origin, float3 direction, float first_t) {
  if (g_first_face < SEEN_THROUGH_FACES || first_t < 0) return false;
  const float height = dot(origin + direction * first_t - s.over, s.geometric);
  return height > -s.bias && height < SEEN_THROUGH_BAND * s.bias;
}

bool SeenThroughOrigin(SurfaceRays s, out float3 origin) {
  origin = s.over;
  const float3 cam_dir = (ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface) / max(s.distance, 1e-3);
  const float pull = min(0.5, 0.25 * s.bias);
  const float facing = dot(cam_dir, s.geometric), slope = max(facing, 0.1);
  const float reach = SEEN_THROUGH_BAND * s.bias / slope;
  if (!(reach > pull)) return false;
  RayDesc seen;
  seen.Origin = s.over + cam_dir * reach;
  seen.Direction = -cam_dir;
  seen.TMin = 0;
  seen.TMax = reach - pull;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> through;
  through.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, seen);
  through.Proceed();
  if (through.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  const float crossing = reach - through.CommittedRayT();  // from the surface, along the camera's ray
  const float over = max(0.0, crossing * facing) + kSeenThroughClear;
  float3 base = s.over + cam_dir * pull + s.geometric * over;
  if (through.CommittedTriangleFrontFace()) {
    const float3 open = s.over + cam_dir * (crossing + kSeenThroughClear / slope);
    const float3 to_base = base - open;
    const float span = length(to_base);
    if (span > 1e-3) {
      RayDesc across;
      across.Origin = open;
      across.Direction = to_base / span;
      across.TMin = 0;
      across.TMax = span;
      RayQuery<RAY_FLAG_CULL_NON_OPAQUE> blocked;
      blocked.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, across);
      blocked.Proceed();
      if (blocked.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        base = open + across.Direction * (0.5 * blocked.CommittedRayT());
    }
  }
  origin = base;
  if (over < s.bias) {
    RayDesc lift;
    lift.Origin = base;
    lift.Direction = s.geometric;
    lift.TMin = 0;
    lift.TMax = s.bias - over;
    float wall;
    origin = base + s.geometric * (FrontFaceOn(lift, wall) ? 0.5 * wall : s.bias - over);
  }
  return true;
}

// `asked`: SeenThroughOrigin was asked for this pixel (once a pixel a frame is enough).
float3 OpenRayOrigin(SurfaceRays s, out bool asked) {
  float3 origin = SafeRayOrigin(s, asked), open;
  if (asked && SeenThroughOrigin(s, open)) origin = open;
  return origin;
}

#if !NO_REACH || PATH_INDIRECT_SPEC || SHARED_GLOSSY
// The far field a ray from `origin` along `direction` takes when it meets nothing within `reach` (GatherRayAt's
// first_reach): the cascades' light at its end with the ray's direction as the normal, exactly (8 probes, Chebyshev
// weighted); false and 0 where no cascade holds that point (the ray then traced on). One function for GatherRayAt and
// PixelLightExtra's open directions (build 41).
bool FarFieldAt(float3 origin, float3 direction, float reach, out float3 far) {
  const bool ok = ProbesIrradiance(origin + direction * reach - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, direction,
                                   -direction, direction, far, true, false, true);
  if (!ok) far = 0;
  return ok;
}
#endif

#if !NO_REACH || PATH_INDIRECT_SPEC || SHARED_GLOSSY || CUT_SCENERY
// Whether GatherRayAt's first hop from `origin` along `direction` meets nothing within `reach` (the same mask, alpha
// test and end: the same answer), traced to its first hit only (PixelLightExtra's open directions, build 41).
bool FirstHopOpen(float3 origin, float3 direction, float reach, uint mask) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0;
  ray.TMax = min(reach, max_distance);
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | kAsDrawn, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
  return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(ray, mask);
}
#endif
// PixelLightExtra's open directions (build 41): true, GatherRayAt's first hop, meeting nothing within its reach, adds
// nothing (no far field looked up): the caller takes the open directions' light itself.
static bool g_far_elsewhere = false;
// PixelLightExtra's closed directions (build 49): true, a first hop meeting a character or prop (its own body, with the
// contact) ends there, the light round the hit from the cascades (as at a path's last hit) in place of a second hop:
// the second hop's random direction from a body was the worst of the contact's noise on skin.
static bool g_dynamic_ends = false;
#if WATER_MATERIAL
#include "water/water_material.hlsli"
static bool g_water_legacy = false;
static float g_water_support = 0;
static bool g_water_material = false;
#endif
// Set by the gathers: their first hop met a character or prop.
static bool g_first_dynamic = false;
// PathIndirectChar takes a learned section's reflectance, or an unseen one's incident
// light so it can substitute a local estimate for just the neutral reflectance.
static bool g_first_learned = false;
static float3 g_first_material = 0;

// Whether the sun is seen from `hit` past what `mask` holds within `within` cm (the characters' own shadows on
// themselves at the contact's hits, build 49).
static const float kNearShadow = 300;  // cm
bool SunSeenWithin(float3 hit, float3 n, float bias, uint mask, float within) {
  RayDesc shadow;
  shadow.Origin = hit + n * bias;
  shadow.Direction = to_sun;
  shadow.TMin = 0;
  shadow.TMax = within;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sun;
  TraceScene(sun, shadow, mask);
  return sun.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(shadow, mask);
}

// The index of the k-th set bit of 128 (k counted from 0; k below countbits of them all).
uint NthSetBit(uint4 bits, uint k) {
  [unroll] for (uint w = 0; w < 4; ++w) {
    const uint c = countbits(bits[w]);
    if (k < c) {
      uint word = bits[w];
      [loop] for (; k > 0; --k) word &= word - 1;
      return w * 32 + firstbitlow(word);
    }
    k -= c;
  }
  return 0;
}

// The bounce cache (bounce_cache.hlsli) in the RR form's diffuse rays (PixelLight, PixelLightExtra, PathIndirect) and
// its own update. Excluded from reflections (REFLECT_RR / REFLECT_RR_CHAR and PathIndirect's glossy specular rays):
// reflecting slowly updating voxel cells on glossy floors/stairs caused slow boiling.
#if (PROBE_PIXEL || PROBE_PIXEL_EXTRA || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR || SHARED_GLOSSY || BOUNCE_UPDATE || MOVING_UPDATE || (PROBE_EYE && !EYE_SETTLE)) && !GATHER_TAG
#define BOUNCE_CACHE 1
#endif
#if BOUNCE_CACHE || BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST || BOUNCE_EMISSIVE || BOUNCE_EMISSIVE_READ
#include "indirect/bounce_cache.hlsli"
#endif
// And the light on what moves, where the pixels' rays meet it.
#define MOVING_CELLS ((PROBE_EYE && !EYE_SETTLE) || PATH_INDIRECT_BASE || PATH_INDIRECT_CHAR || MOVING_UPDATE || BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST)
#if MOVING_CELLS
#include "indirect/moving_cells.hlsli"
#endif

float3 ClampEmissive(float3 em, float cap) {
  const float peak = max(em.r, max(em.g, em.b));
  return peak > cap ? em * (cap / peak) : em;
}

// A surface point's rays' start `bias` off it along its normal, clamped short of any opposing wall within `bias`, so
// a point on the back of pipes/trim facing a thin exterior bulkhead never starts its rays on the exterior side of the
// wall (the bounce cache's update and a pixel ray's hit with no cell's light).
float3 WallSafeOrigin(float3 at, float3 normal, float bias) {
  float3 origin = at + normal * bias;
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
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) origin = qray.Origin + normal * (0.5 * q.CommittedRayT());
  }
  return origin;
}

// How far over a ray's hit its own rays start, to the light and on: over our copy of the environment as far as over the
// picture's surfaces; over a character or a prop, which our scene has as the game draws it, next to nothing. From 3 cm
// off the inner side of a collar they began inside the neck, and had the light behind it. (Off strands as far as off
// the environment: those beside them do not shade them, whose colour is that of all of them.)
float HitLift(float3 hit, float3 camera, bool drawn) {
  const float distance = length(hit - camera);
  return drawn ? CloseLift(normal_bias, normal_scale, distance) : normal_bias + normal_scale * distance;
}

#if FAR_LIGHT
// Set by GatherRaySharcFast where it is to leave the light at its reach to the caller: its first hop met nothing before.
static bool g_first_open = false;
#endif
