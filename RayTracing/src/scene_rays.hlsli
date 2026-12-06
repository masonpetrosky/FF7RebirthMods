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

// The camera's ray to `surface` (a surface point from the scene depth) into every instance, to at most 10 cm past
// it: `query` holds its nearest hit, and the result says whether that lies within 10 cm of the surface (what the
// camera sees there is ours: not the sky, not something of ours in front, not nothing).
bool TraceCameraTo(inout RayQuery<RAY_FLAG_NONE> query, float3 surface) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float distance = length(surface - camera);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = (surface - camera) / max(distance, 1e-3);
  ray.TMin = 0;
  ray.TMax = distance + 10;
  TraceScene(query, ray, 0xFF);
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
