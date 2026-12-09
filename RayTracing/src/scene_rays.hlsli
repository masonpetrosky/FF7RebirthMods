// What our passes trace, in one place (docs/plan.md, "Code health before stage 5" (9)): the view's surface points from
// the scene depth, and rays against the scene's TLAS with masked surfaces cut as the game's materials cut
// (alpha.hlsli). Include after alpha.hlsli; the includer declares the scene, `RaytracingAccelerationStructure Scene`,
// and the View's rows, `float4 ViewRows[FF7RT_VIEW_ROWS]` (view_layout.h).
// SPDX-License-Identifier: MIT

// The translated world point at clip space `ndc` (x right, y up) and device depth `device_z` (reverse Z).
float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD] +
                   ndc.y * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 1] +
                   device_z * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 2] +
                   ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 3];
  return h.xyz / h.w;
}

// The translated world point of a pixel's centre in the view rect at its device depth.
float3 SurfaceAt(int2 pixel, float device_z) {
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  return Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
}

// Traces `ray` in the scene's instances that `mask` selects with `query` (its flags say what it keeps: the nearest hit,
// or the first for a shadow ray); a candidate on a masked surface is committed where its mask keeps it. The query's
// committed hit is then the result.
template <typename Query>
void TraceScene(inout Query query, RayDesc ray, uint mask) {
  query.TraceRayInline(Scene, RAY_FLAG_NONE, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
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
uint TraceSceneAsSeen(inout Query query, RayDesc ray, float seen, out uint first_passed, out float first_passed_t) {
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
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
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
  TraceScene(query, ray, 0xFF);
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
