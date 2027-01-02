// What our passes trace, in one place (docs/plan.md, "Code health before stage 5" (9)): the view's surface points from
// the scene depth (view_point.hlsli), and rays against the scene's TLAS with masked surfaces cut as the game's materials cut
// (alpha.hlsli). Include after alpha.hlsli; the includer declares the scene, `RaytracingAccelerationStructure Scene`,
// and the View's rows, `float4 ViewRows[FF7RT_VIEW_ROWS]` (view_layout.h).
// SPDX-License-Identifier: MIT

#include "gpu/view_point.hlsli"

// How our rays meet the scene: faces as the game draws them. What it draws from the front alone it does not show from
// behind, and light passes there too: a cabin's portholes are holes in its lining, with the hull's one-sided skin whole
// behind them. Instances say which (draw_geometry.hlsl, kBothSides): sets and props, never the level or people.
static const uint kAsDrawn = RAY_FLAG_CULL_BACK_FACING_TRIANGLES;
#ifdef FF7RT_FOLIAGE_FIT
#include "lighting/leaf_keep.hlsli"
#endif


// Traces `ray` in the scene's instances that `mask` selects with `query` (its flags say what it keeps: the nearest hit,
// or the first for a shadow ray); a candidate on a masked surface is committed where its mask keeps it. The query's
// committed hit is then the result.
template <typename Query>
void TraceScene(inout Query query, RayDesc ray, uint mask, uint faces = kAsDrawn) {
  query.TraceRayInline(Scene, faces, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
}

// Whether a light's ray that met nothing nearer than `met` (cm) left by the back of a one-sided face, and not through a
// window before it but a crack: then it brings no light. Under the ceiling of Chapter 12's aircraft a pipe lay in full sun
// by the gap between lining and hull, and claws and soles shone where they touch its floor, for just under that nothing
// shut the daylight out. So from where the ray crosses the hull four rays go back beside it, kOpening to each side. What
// they come upon first is the lining's outside, or a floor's, where there is no opening. Shut on two opposite sides it is
// a crack: a slit narrower than 13 to 18 cm, a spot under a floor.
static const uint kOneSided = 0x80;  // InstanceMask bit of what is met from its front alone (draws.hpp)
static const float kOpening = 18, kLiningWithin = 60, kHullWithin = 600;  // cm

// 0 open, 1 shut, 2 a back beyond the receiver which needs the opposite side to confirm it.
uint ShutBeside(float3 at, float3 back, float reach, bool check_lining) {
  RayDesc r;
  r.Origin = at;
  r.Direction = back;
  r.TMin = 0;
  r.TMax = min(reach, kLiningWithin);
  // Near the hull what is drawn from both sides is lining too, or cut out: a canvas under the roof.
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> lining;
  lining.TraceRayInline(Scene, RAY_FLAG_CULL_FRONT_FACING_TRIANGLES, 0x04u, r);  // kDynamic
  lining.Proceed();
  if (lining.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 1;
  r.TMax = check_lining ? reach + (2 * kOpening - 4) : reach;
  // (Where the hull curves the ray may start outside it, and meets its front first.)
  [loop] for (uint i = 0; i < 2; ++i) {
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(Scene, RAY_FLAG_NONE, kOneSided, r);
    q.Proceed();
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0;
    if (!q.CommittedTriangleFrontFace()) return q.CommittedRayT() <= reach ? 1 : 2;
    if (q.CommittedRayT() > 2 * kOpening) return 0;
    r.TMin = q.CommittedRayT() + 0.01;
  }
  return 0;
}

// A seam may run right along the receiver. Look for one continuous lining on the two sides of the ray,
// near the receiver itself. A distant window edge can close the same two long rays.
bool LiningAcross(RayDesc r, float3 offset, float reach, uint2 hull) {
  r.Origin += offset;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_CULL_FRONT_FACING_TRIANGLES> side;
  side.TraceRayInline(Scene, RAY_FLAG_NONE, kOneSided, r);
  side.Proceed();
  if (side.CommittedStatus() != COMMITTED_TRIANGLE_HIT || side.CommittedInstanceIndex() != hull.x ||
      side.CommittedGeometryIndex() == hull.y) return false;
  const uint lining = side.CommittedGeometryIndex();
  const float a = side.CommittedRayT() - reach;
  r.Origin -= 2 * offset;
  side.TraceRayInline(Scene, RAY_FLAG_NONE, kOneSided, r);
  side.Proceed();
  if (side.CommittedStatus() != COMMITTED_TRIANGLE_HIT || side.CommittedInstanceIndex() != hull.x ||
      side.CommittedGeometryIndex() != lining) return false;
  const float b = side.CommittedRayT() - reach;
  // The two sides straddle the receiver. Their midpoint is within half the lateral offset of it.
  return a * b <= 0 && abs(a + b) <= kOpening;
}

bool ShutAcross(RayDesc ray, float t, float3 at, float3 offset, uint2 hull, bool check_lining) {
  const uint left = ShutBeside(at + offset, -ray.Direction, t + 4, check_lining);
  if (left == 0) return false;
  const uint right = ShutBeside(at - offset, -ray.Direction, t + 4, check_lining);
  if (right == 0) return false;
  if (!check_lining || (left == 1 && right == 1)) return true;

  const float reach = min(t - 0.5, 2 * kOpening);
  if (reach <= 0) return false;
  RayDesc r;
  r.Origin = ray.Origin + reach * ray.Direction;
  r.Direction = -ray.Direction;
  r.TMin = 0;
  r.TMax = reach + 2 * kOpening;
  return LiningAcross(r, offset, reach, hull);
}

bool ThroughCrack(RayDesc ray, uint mask, float met = 1e30, bool check_lining = false) {
  ray.TMax = min(min(ray.TMax, met - 0.01), kHullWithin);
  if (mask == 0x02u || !(ray.TMax > ray.TMin)) return false;  // (kStatic: the level is met from both sides)
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_CULL_FRONT_FACING_TRIANGLES, kOneSided, ray);
  q.Proceed();
  if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  const float t = q.CommittedRayT();
  const float3 d = ray.Direction, at = ray.Origin + d * (t - 0.5);
  const float3 a = normalize(cross(d, abs(d.z) < 0.7 ? float3(0, 0, 1) : float3(1, 0, 0))) * kOpening, b = cross(d, a);
  const uint2 hull = uint2(q.CommittedInstanceIndex(), q.CommittedGeometryIndex());
  return ShutAcross(ray, t, at, a, hull, check_lining) || ShutAcross(ray, t, at, b, hull, check_lining);
}

// The nearest opaque face of the level that `ray` meets from its front; false where there is none. (Its instances are met
// from both sides whatever a ray's flags say: past a back the ray goes on.)
bool FrontFaceOn(RayDesc ray, out float t) {
  t = 0;
  [loop] for (uint pass = 0; pass < 4 && ray.TMin < ray.TMax; ++pass) {
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, 0x02u, ray);  // kStatic
    q.Proceed();
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
    t = q.CommittedRayT();
    if (q.CommittedTriangleFrontFace()) return true;
    ray.TMin = t;
  }
  return false;
}

// A camera ray as the game shows along it. The scene depth is what the game's camera sees; nearer than it our scene
// may hold what the game does not show there, and that is no fault of our scene's (session 109, on the ship's deck:
// the camera swung into a parasol's canopy, which the game stops showing around its camera while it goes on drawing
// it; our rays met the canopy on 93% of the view, the frame was judged not to fit and stayed with the game's light
// for as long as the camera stood there):
//   - anything nearer than the game's near plane (NearPlaneAlong: 10 cm in play): its rasterizer clips it. Session
//     109, a run through the ship's hall: the camera brushed a palm's fronds, and for one frame 1,722 of 2,238 points
//     met a frond 4-10 cm from the camera; the frame was judged not to fit, the game's light flashed in for it and our
//     passes' histories began again, twice within 80 ms;
//   - a character or a prop: the game fades or hides what stands around its camera, so nearer than `seen` cm the ray
//     meets the environment alone (its instances' mask bit, draws.hpp kStatic);
//   - a one-sided face met from behind: the game's rasterizer culls it (the camera inside a mesh's shell), so the ray
//     goes on past it, past at most kCulledFaces of them. The instances carry the game's winding (DXR's front-face
//     flag calls 97% of the faces the camera sees fronts, tests/probes_test.cpp);
//   - a cut-out surface (a masked material: foliage), from either side: our cut-out is a mask of at most 512 texels
//     a side over the mesh as we decoded it, not the game's to the texel, so where the game shows something farther
//     its surface is open and ours is not (the same palm from 0.3 to 2 m away: of the 190-270 points our scene was
//     nearer at, every one met a cut-out surface, none an opaque face). The ray goes on past all of them.
// What is left nearer than `seen` is an opaque face of the environment met from the front: scenery of another place
// (the pause menu's stage, session 93), which the ray is judged by. From `seen` on the ray meets everything. `query`
// holds the hit the ray is judged by; the result is how many things the ray went past nearer than `seen` (each culled
// face, and one for the cut-out surfaces), `first_passed` the instance of the nearest of them (0xFFFFFFFF: none) and
// `first_passed_t` where on the ray it was met.
static const uint kCulledFaces = 8;

// The distance in cm from the camera along the unit `direction` to the game's near plane (reverse Z: device depth 1);
// 0 where the View gives none.
float NearPlaneAlong(float3 direction) {
  const float3 to_centre = Unproject(float2(0, 0), 1.0) - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float t = dot(to_centre, to_centre) / dot(direction, to_centre);  // the plane's distance over the cosine
  return t > 0 && t < 1e6 ? t : 0;
}

template <typename Query>
uint TraceSceneAsSeen(inout Query query, RayDesc ray, float seen, out uint first_passed, out float first_passed_t,
                      uint2 pixel=0, float device_z=0) {
#ifdef FF7RT_FOLIAGE_FIT
  uint foliage=0;
#endif
  uint passed = 0;
  first_passed = 0xFFFFFFFFu;
  first_passed_t = 0;
  ray.TMin = max(ray.TMin, NearPlaneAlong(ray.Direction));
  RayDesc nearer = ray;
  nearer.TMax = min(seen, ray.TMax);
  float cut_t = 1e30;  // the nearest cut-out surface met nearer than `seen`
  uint cut_instance = 0xFFFFFFFFu;
  bool in_the_way = false;
  for (uint pass = 0; pass <= kCulledFaces && nearer.TMin < nearer.TMax; ++pass) {
    query.TraceRayInline(Scene, RAY_FLAG_NONE, 0x02u, nearer);  // kStatic
    while (query.Proceed()) {  // a cut-out surface's candidate is never committed: the ray goes on past it
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && query.CandidateTriangleRayT() < cut_t &&
#ifdef FF7RT_FOLIAGE_FIT
          LeafKeep(query,pixel,device_z,0,false,environment_instances,foliage)) {
#else
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
#endif
        cut_t = query.CandidateTriangleRayT();
        cut_instance = query.CandidateInstanceIndex();
      }
    }
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) break;
    if (query.CommittedTriangleFrontFace() || pass == kCulledFaces) {
      in_the_way = true;
      break;
    }
    if (passed++ == 0) {
      first_passed = query.CommittedInstanceIndex();
      first_passed_t = query.CommittedRayT();
    }
    nearer.TMin = min(query.CommittedRayT() * (1 + 1e-5) + 0.01, nearer.TMax);  // on from just past it
  }
  // A candidate is met in no order: a cut-out surface counts as passed where it lies before what is in the way.
  if (cut_t < (in_the_way ? query.CommittedRayT() : nearer.TMax)) {
    if (passed++ == 0 || cut_t < first_passed_t) {
      first_passed = cut_instance;
      first_passed_t = cut_t;
    }
  }
  if (in_the_way) return passed;
  ray.TMin = max(ray.TMin, nearer.TMax);
#ifdef FF7RT_FOLIAGE_FIT
  LeafTrace(query,ray,0xff,pixel,device_z,0,false,environment_instances,foliage);
#else
  TraceScene(query, ray, 0xFF);
#endif
  return passed;
}

template <typename Query>
uint TraceSceneAsSeen(inout Query query, RayDesc ray, float seen, out uint first_passed) {
  float first_passed_t;
  return TraceSceneAsSeen(query, ray, seen, first_passed, first_passed_t);
}

// Whether a character or prop of ours stands on the ray nearer than `seen` cm (one the game does not show there).
bool HiddenOnRay(RayDesc ray, float seen) {
  ray.TMax = min(seen, ray.TMax);
  if (!(ray.TMin < ray.TMax)) return false;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, 0x04u);  // kDynamic
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// The camera's ray to `surface` (a surface point from the scene depth) into every instance, to at most 10 cm past
// it: `query` holds its nearest hit, and the result says whether that lies within 10 cm of the surface (what the
// camera sees there is ours: not the sky, not something of ours in front, not nothing). Seen as the game shows
// (TraceSceneAsSeen): a face of ours the game culls, or a character or prop it hides, on the way is not in front.
bool TraceCameraTo(inout RayQuery<RAY_FLAG_NONE> query, float3 surface) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = 0;
  ray.TMax = distance + 10;
  uint first_passed;
  TraceSceneAsSeen(query, ray, distance - 10, first_passed);
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT && query.CommittedRayT() >= distance - 10;
}

// Same surface identification restricted to the 20 cm window [distance - 10, distance + 10] around the Z-buffer surface:
// skips intermediate BVH traversal from the camera when the depth buffer already guarantees visibility at `surface`.
bool TraceCameraToNear(inout RayQuery<RAY_FLAG_NONE> query, float3 surface) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = max(0.0, distance - 10.0);
  ray.TMax = distance + 10.0;
  TraceScene(query, ray, 0xFF);
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

// Exact character/prop surface classification: traces only dynamic instances (kDynamic = 0x04) in [d - 10, d + 10],
// letting hardware RT cores skip all static environment instances on the ~90% of pixels not on a character. Only when
// a dynamic triangle is hit at t_dyn does it verify no static surface (kStatic = 0x02) lies closer in [d - 10, t_dyn].
// 0: neither; 1: a prop; 2: a character (a skinned draw: its instance's contribution to the hit group index 1,
// draw_geometry.hlsl BatchInstances).
uint DynamicSurfaceKind(float3 surface) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = max(0.0, distance - 10.0);
  ray.TMax = distance + 10.0;
  RayQuery<RAY_FLAG_NONE> dyn;
  TraceScene(dyn, ray, 0x04u);
  if (dyn.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0;
  const uint kind = (dyn.CommittedInstanceContributionToHitGroupIndex() & 1u) != 0 ? 2 : 1;
  ray.TMax = dyn.CommittedRayT();
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> env;
  env.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, 0x02u, ray);
  while (env.Proceed()) {
    if (env.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(env.CandidateInstanceID(), env.CandidateGeometryIndex(), env.CandidatePrimitiveIndex(),
                         env.CandidateTriangleBarycentrics())) {
      env.CommitNonOpaqueTriangleHit();
      break;
    }
  }
  return env.CommittedStatus() != COMMITTED_TRIANGLE_HIT ? kind : 0;
}

bool IsCharacterSurface(float3 surface) { return DynamicSurfaceKind(surface) != 0; }
