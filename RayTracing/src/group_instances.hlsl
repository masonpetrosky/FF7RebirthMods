// TLAS instances for one captured rendering group in game (docs/plan.md, stage 1): one D3D12_RAYTRACING_INSTANCE_DESC
// per control point of our copy, its BLAS that of the control point's prefab (control point +0 & 0x3FFFFFFF; no BLAS:
// the instance is inactive), its transform the game's own (accel_instances.hlsl, checked in tests/rt_test.cpp):
//   translated world = rotate(q, p) + (PreViewTranslation + ((control point + group origin) + MassiveEnvironmentOrigin))
// with MassiveEnvironmentOrigin from the base pass's $Globals and PreViewTranslation from its View, read here from
// the game's own constant buffers of that dispatch.
// SPDX-License-Identifier: MIT

ByteAddressBuffer ControlPoints : register(t0);  // our copy: 32 bytes each
ByteAddressBuffer Blases : register(t1);         // uint2 per prefab: its BLAS address (0: none yet)
RWByteAddressBuffer Descs : register(u0);        // 64 bytes per instance

cbuffer Globals : register(b0) {  // the game's $Globals at the base pass
  float4 MassiveEnvironmentOrigin;
};
cbuffer View : register(b1) {  // the game's View at the base pass
  float4 ViewRows[160];  // View_PreViewTranslation at byte 1248 = row 78
};
cbuffer Constants : register(b2) {
  uint cp_count;
  uint prefab_count;
  uint first_instance;
  uint instance_capacity;
  float3 group_origin;  // RenderDataPositions of the group
  uint instance_id_base;  // InstanceID = base + control point (24 bits)
};

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i >= cp_count || first_instance > instance_capacity || i >= instance_capacity - first_instance) return;
  const uint4 head = ControlPoints.Load4(i * 32);
  const float3 position = asfloat(head.yzw);
  const float4 q = asfloat(ControlPoints.Load4(i * 32 + 16));
  const uint prefab = head.x & 0x3FFFFFFFu;
  const uint2 blas = prefab < prefab_count ? Blases.Load2(prefab * 8) : uint2(0, 0);
  const uint mask = (blas.x | blas.y) != 0 ? 0xFFu : 0u;
  precise const float3 t = ViewRows[78].xyz + ((position + group_origin) + MassiveEnvironmentOrigin.xyz);
  const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
  const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
  const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
  const uint at = (first_instance + i) * 64;
  Descs.Store4(at, asuint(float4(1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), t.x)));
  Descs.Store4(at + 16, asuint(float4(2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), t.y)));
  Descs.Store4(at + 32, asuint(float4(2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), t.z)));
  Descs.Store4(at + 48, uint4(((instance_id_base + i) & 0xFFFFFFu) | (mask << 24), 0, blas.x, blas.y));
}
