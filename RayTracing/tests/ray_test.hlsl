// Rays against our TLAS with inline ray queries (DXR 1.1), for the offline test and the in-game primary-ray check:
// per ray the nearest hit, everything opaque, no face culling.
// SPDX-License-Identifier: MIT

RaytracingAccelerationStructure Scene : register(t0);
ByteAddressBuffer Rays : register(t1);  // 32 bytes: origin.xyz, tmin, direction.xyz, tmax
// 16 bytes: t (-1 when nothing is hit), instance index, primitive index, geometry index | front face << 31.
RWByteAddressBuffer Hits : register(u0);

cbuffer Constants : register(b0) {
  uint ray_count;
  uint3 unused;
};

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= ray_count) return;
  const float4 a = asfloat(Rays.Load4(thread.x * 32)), b = asfloat(Rays.Load4(thread.x * 32 + 16));
  RayDesc ray;
  ray.Origin = a.xyz;
  ray.TMin = a.w;
  ray.Direction = b.xyz;
  ray.TMax = b.w;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
  while (query.Proceed()) {
  }
  uint4 hit = uint4(asuint(-1.0f), 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    hit = uint4(asuint(query.CommittedRayT()), query.CommittedInstanceIndex(), query.CommittedPrimitiveIndex(),
                query.CommittedGeometryIndex() | (query.CommittedTriangleFrontFace() ? 0x80000000u : 0u));
  Hits.Store4(thread.x * 16, hit);
}
