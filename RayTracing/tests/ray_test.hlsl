// Rays against our TLAS with inline ray queries (DXR 1.1), for the offline test and the in-game primary-ray check:
// per ray the nearest hit, everything opaque, no face culling. CUT_OUT: what a mask cuts out lets a ray through, as for
// the add-on's own rays (alpha.hlsli).
// SPDX-License-Identifier: MIT

RaytracingAccelerationStructure Scene : register(t0);
ByteAddressBuffer Rays : register(t1);  // 32 bytes: origin.xyz, tmin, direction.xyz, tmax
// 16 bytes: t (-1 when nothing is hit), instance index (CUT_OUT: InstanceID), primitive index,
// geometry index | front face << 31.
RWByteAddressBuffer Hits : register(u0);

cbuffer Constants : register(b0) {
  uint ray_count;
  uint alpha_records;  // CUT_OUT: alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint asks;  // the instances whose mask has one of these bits (draws.hpp)
};

#if CUT_OUT
ByteAddressBuffer Records : register(t2);
ByteAddressBuffer UvSoup : register(t3);
ByteAddressBuffer Masks : register(t4);
#include "lighting/alpha.hlsli"
#define RAY_FLAGS RAY_FLAG_NONE
#else
#define RAY_FLAGS RAY_FLAG_FORCE_OPAQUE
#endif

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= ray_count) return;
  const float4 a = asfloat(Rays.Load4(thread.x * 32)), b = asfloat(Rays.Load4(thread.x * 32 + 16));
  RayDesc ray;
  ray.Origin = a.xyz;
  ray.TMin = a.w;
  ray.Direction = b.xyz;
  ray.TMax = b.w;
  RayQuery<RAY_FLAGS> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, asks, ray);
  while (query.Proceed()) {
#if CUT_OUT
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
#endif
  }
  uint4 hit = uint4(asuint(-1.0f), 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    hit = uint4(asuint(query.CommittedRayT()),
#if CUT_OUT
                query.CommittedInstanceID(),
#else
                query.CommittedInstanceIndex(),
#endif
                query.CommittedPrimitiveIndex(),
                query.CommittedGeometryIndex() | (query.CommittedTriangleFrontFace() ? 0x80000000u : 0u));
  Hits.Store4(thread.x * 16, hit);
}
