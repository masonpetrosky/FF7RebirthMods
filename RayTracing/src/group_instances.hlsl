// TLAS instances for one captured rendering group in game (docs/plan.md, stage 1): one D3D12_RAYTRACING_INSTANCE_DESC
// per control point of our copy, its BLAS that of the control point's prefab (control point +0 & 0x3FFFFFFF; no BLAS:
// the instance is inactive), its transform the game's own (as tests/accel_instances.hlsl, checked in tests/rt_test.cpp):
//   translated world = rotate(q, p) + (PreViewTranslation + ((control point + group origin) + MassiveEnvironmentOrigin))
// with MassiveEnvironmentOrigin from the base pass's $Globals and PreViewTranslation from its View, read here from
// the game's own constant buffers of that dispatch. The instance's ID is its prefab's first mesh record (alpha.hlsli),
// and an instance whose prefab has no mesh with a mask that can drop a texel is forced opaque (its BLAS geometries are
// all built non-opaque: masks may come after the BLAS).
// Build 3 (7b), after session 20's slivers: the rotation is made from the quaternion as it is, so a control point that
// is not a rigid placement (a quaternion not of unit length, a position not finite or past kMaxPosition: a copy caught
// as its group streams) would be a scaled and sheared instance; it places nothing instead, and its group's counter in
// Guards counts it (guard_offset ~0: none).
// SPDX-License-Identifier: MIT

#include "view_layout.h"

ByteAddressBuffer ControlPoints : register(t0);  // our copy: 32 bytes each
ByteAddressBuffer Blases : register(t1);   // per prefab 16 bytes: its BLAS address (0: none yet), first record, meshes
ByteAddressBuffer Records : register(t2);  // uint2 per mesh (mesh_records.hlsl)
RWByteAddressBuffer Descs : register(u0);        // 64 bytes per instance
RWByteAddressBuffer Guards : register(u1);       // per group of the scene: its control points placed nowhere

cbuffer Globals : register(b0) {  // the game's $Globals at the base pass
  float4 MassiveEnvironmentOrigin;
};
cbuffer View : register(b1) {  // the game's View at the base pass
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b2) {
  uint cp_count;
  uint prefab_count;
  uint first_instance;
  uint instance_capacity;
  float3 group_origin;  // RenderDataPositions of the group
  uint records_count;  // Records' size in records
  uint guard_offset;   // its counter in Guards (~0: none)
};

static const uint kForceOpaque = 0x4;  // D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE
// D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE: the game's meshes wind their front faces counter-
// clockwise, DXR's default clockwise (on Kalm the default called none of the faces the camera sees a front,
// tests/probes_test.cpp); the probes tell inside from outside by the faces their rays meet (probes.hlsl, Trace).
static const uint kFrontCounterClockwise = 0x2;
static const uint kMostMeshes = 256;   // a prefab with more is never forced opaque
static const float kMaxPosition = 1e8;  // cm: 1,000 km

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i >= cp_count || first_instance > instance_capacity || i >= instance_capacity - first_instance) return;
  const uint4 head = ControlPoints.Load4(i * 32);
  const float3 position = asfloat(head.yzw);
  const float4 q = asfloat(ControlPoints.Load4(i * 32 + 16));
  const uint prefab = head.x & 0x3FFFFFFFu;
  const uint4 entry = prefab < prefab_count ? Blases.Load4(prefab * 16) : uint4(0, 0, 0, 0);
  const uint2 blas = entry.xy;
  const uint mask = (blas.x | blas.y) != 0 ? 0xFBu : 0u;  // all bits except kDynamic (0x04: characters and props only)
  // Forced opaque unless a mesh's mask can drop a texel (masked or transparent); records past the buffer: opaque.
  bool opaque = entry.w <= kMostMeshes;
  for (uint m = 0; m < entry.w && m < kMostMeshes && opaque; ++m) {
    const uint r = entry.z + m;
    const uint record = r < records_count ? Records.Load2(r * 8).y : 0;
    opaque = (record >> 30) != 3 && record != 0x40000001u;
  }
  precise const float3 t =
      ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz + ((position + group_origin) + MassiveEnvironmentOrigin.xyz);
  const uint at = (first_instance + i) * 64;
  // A placement that is not a rigid one (NaN fails every comparison) places nothing, counted for its group when it had
  // a BLAS: an inactive instance (no BLAS, mask 0, a zero transform), so that it is not in the TLAS's bounds either.
  const float qq = dot(q, q);
  const bool rigid = qq >= 0.9 && qq <= 1.1 && all(abs(position) <= kMaxPosition) && all(abs(t) <= kMaxPosition);
  if (!rigid) {
    uint previous;
    if (mask != 0 && guard_offset != 0xFFFFFFFFu) Guards.InterlockedAdd(guard_offset, 1, previous);
    Descs.Store4(at, uint4(0, 0, 0, 0));
    Descs.Store4(at + 16, uint4(0, 0, 0, 0));
    Descs.Store4(at + 32, uint4(0, 0, 0, 0));
    Descs.Store4(at + 48, uint4(0, 0, 0, 0));
    return;
  }
  const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
  const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
  const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
  Descs.Store4(at, asuint(float4(1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), t.x)));
  Descs.Store4(at + 16, asuint(float4(2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), t.y)));
  Descs.Store4(at + 32, asuint(float4(2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), t.z)));
  const uint flags = kFrontCounterClockwise | (opaque ? kForceOpaque : 0);
  Descs.Store4(at + 48, uint4((entry.z & 0xFFFFFFu) | (mask << 24), flags << 24, blas.x, blas.y));
}
