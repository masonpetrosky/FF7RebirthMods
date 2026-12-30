// TLAS instances from the environment's control points (docs/plan.md, stage 1 environment capture design, step 4):
// one D3D12_RAYTRACING_INSTANCE_DESC per instance, with the game's own transform (docs/recon.md "The environment's
// mesh shader, decoded"):
//   translated world = rotate(q, p) + (PreViewTranslation + ((control point + group origin) + MassiveEnvironmentOrigin))
// The offset is summed in that order in float, as the game's mesh shader does (precise: no reassociation); the
// rotation becomes the matrix of q, which equals the shader's p + w t + q x t (t = 2 q x p) for any q.
// Every index is checked; an instance with a bad reference is made inactive (no BLAS, mask 0).
// SPDX-License-Identifier: MIT

ByteAddressBuffer ControlPoints : register(t0);  // 32 bytes: +0 primitive, +4 float3 position, +16 float4 rotation
ByteAddressBuffer Instances : register(t1);      // uint4 per instance: control point, group slot, BLAS, 0
ByteAddressBuffer Groups : register(t2);         // float4 per group slot: RenderDataPositions[group].xyz
ByteAddressBuffer Blases : register(t3);         // uint2 per BLAS: its GPU address
RWByteAddressBuffer Descs : register(u0);        // 64 bytes per instance

cbuffer Constants : register(b0) {
  uint instance_count;
  uint control_point_count;
  uint group_count;
  uint blas_count;
  float3 environment_origin;  // $Globals.MassiveEnvironmentOrigin
  uint unused0;
  float3 pre_view_translation;  // View_PreViewTranslation
  uint unused1;
};

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i >= instance_count) return;
  const uint4 instance = Instances.Load4(i * 16);
  float4 rows[3] = {float4(0, 0, 0, 0), float4(0, 0, 0, 0), float4(0, 0, 0, 0)};
  uint2 blas = uint2(0, 0);
  uint mask = 0;
  if (instance.x < control_point_count && instance.y < group_count && instance.z < blas_count) {
    const float3 position = asfloat(ControlPoints.Load3(instance.x * 32 + 4));
    const float4 q = asfloat(ControlPoints.Load4(instance.x * 32 + 16));
    const float3 origin = asfloat(Groups.Load3(instance.y * 16));
    precise const float3 t = pre_view_translation + ((position + origin) + environment_origin);
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    rows[0] = float4(1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), t.x);
    rows[1] = float4(2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), t.y);
    rows[2] = float4(2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), t.z);
    blas = Blases.Load2(instance.z * 8);
    mask = (blas.x | blas.y) != 0 ? 0xFFu : 0u;
  }
  const uint at = i * 64;
  Descs.Store4(at, asuint(rows[0]));
  Descs.Store4(at + 16, asuint(rows[1]));
  Descs.Store4(at + 32, asuint(rows[2]));
  // InstanceID (24 bits) = the instance's index, mask; hit group contribution 0, the game's winding (front faces
  // counter-clockwise, as src/capture/group_instances.hlsl's instances); the BLAS.
  Descs.Store4(at + 48, uint4((i & 0xFFFFFFu) | (mask << 24), 0x2u << 24, blas.x, blas.y));
}
