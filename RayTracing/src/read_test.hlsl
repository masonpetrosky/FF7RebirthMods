// GPU read test (stage 1, probe build 3): reads the environment's meshlets through the game's own descriptor tables
// and root constant buffers of one environment mesh dispatch (bound to this pass's root signature at the same
// registers), decodes the vertices of every meshlet that dispatch's list references, places them by their control
// points and accumulates a vertex count and a world-space bounding box. Indexes only array elements the game's own
// list references (the same reads the game's mesh shader makes). Declarations as in the game's MainInBasePass.
// SPDX-License-Identifier: MIT

struct ControlPoint {
  uint primitive;
  float3 position;
  float4 rotation;  // quaternion
};

struct Meshlet {
  uint vertex_count;
  uint vertex_offset;
  uint primitive_count;
  uint primitive_offset;
};

Buffer<uint2> BatchedMeshlets : register(t0, space0);
Buffer<uint> BatchedMeshletsOffset0 : register(t1, space0);
Buffer<uint> InstanceCount : register(t2, space0);  // RearrangedIndirectDispatchMeshInstanceCountSRV
StructuredBuffer<ControlPoint> ControlPoints[] : register(t0, space1);
StructuredBuffer<Meshlet> Meshlets[] : register(t0, space3);
Buffer<uint> UniqueVertexIndices[] : register(t0, space4);
Buffer<float> Positions[] : register(t0, space6);

cbuffer Globals : register(b0, space0) {
  float4 MassiveEnvironmentOrigin;   // 0
  float4 GlobalsPadding[24];         // 16 .. 399
  int4 MassiveEnvironmentCounts;     // 400
};

cbuffer View : register(b1, space0) {
  float4 ViewPadding[75];            // 0 .. 1199
  float3 View_WorldCameraOrigin;     // 1200
};

cbuffer Groups : register(b2, space0) {
  float4 RenderDataPositions[128];   // float3 per group, 16-byte stride
};

// Output (32-bit words): 0 meshlets, 1 vertices, 2 the dispatch's meshlet count, 3 skipped entries (group out of
// range), 4-6 sortable min x y z, 7-9 sortable max x y z, 10-12 camera x y z (float bits), 13-14 counts x y,
// 15 lowest group, 16 highest group.
RWByteAddressBuffer Output : register(u0, space99);

static const uint kThreads = 64 * 256;

uint Sortable(float f) {
  const uint u = asuint(f);
  return (u & 0x80000000u) != 0 ? ~u : (u | 0x80000000u);
}

float3 Rotate(float4 q, float3 p) {
  const float3 t = 2.0f * cross(q.xyz, p);
  return p + q.w * t + cross(q.xyz, t);
}

[numthreads(1, 1, 1)] void Clear() {
  Output.Store4(0, uint4(0, 0, 0, 0));
  Output.Store3(16, uint3(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu));
  Output.Store3(28, uint3(0, 0, 0));
  Output.Store4(40, uint4(0, 0, 0, 0));
  Output.Store3(56, uint3(0, 0xFFFFFFFFu, 0));
}

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const int4 counts = MassiveEnvironmentCounts;
  if (counts.y < 0 || counts.y >= 256) return;
  const uint count = InstanceCount[counts.y];
  const uint base = BatchedMeshletsOffset0[counts.y];
  if (thread.x == 0) {
    Output.Store(8, count);
    Output.Store3(40, asuint(View_WorldCameraOrigin));
    Output.Store2(52, uint2(counts.x, counts.y));
  }
  for (uint i = thread.x; i < count; i += kThreads) {
    const uint2 entry = BatchedMeshlets[base + i];
    const int group = int(entry.x >> 24) - counts.x;
    if (group < 0 || group >= 128) {
      uint skipped;
      Output.InterlockedAdd(12, 1, skipped);
      continue;
    }
    const uint meshlet_index = entry.x & 0xFFFFFFu;
    const uint control_point = entry.y & 0xFFFFFu;
    const Meshlet m = Meshlets[NonUniformResourceIndex(group)][meshlet_index];
    const ControlPoint c = ControlPoints[NonUniformResourceIndex(group)][control_point];
    const float3 origin = RenderDataPositions[group].xyz + c.position + MassiveEnvironmentOrigin.xyz;
    uint3 lo = uint3(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu), hi = uint3(0, 0, 0);
    const uint vertices = min(m.vertex_count, 256u);
    for (uint v = 0; v < vertices; ++v) {
      const uint index = UniqueVertexIndices[NonUniformResourceIndex(group)][m.vertex_offset + v];
      const float3 p = float3(Positions[NonUniformResourceIndex(group)][index * 3],
                              Positions[NonUniformResourceIndex(group)][index * 3 + 1],
                              Positions[NonUniformResourceIndex(group)][index * 3 + 2]);
      const float3 w = Rotate(c.rotation, p) + origin;
      const uint3 s = uint3(Sortable(w.x), Sortable(w.y), Sortable(w.z));
      lo = min(lo, s);
      hi = max(hi, s);
    }
    uint unused;
    Output.InterlockedAdd(0, 1, unused);
    Output.InterlockedAdd(4, vertices, unused);
    Output.InterlockedMin(16, lo.x, unused);
    Output.InterlockedMin(20, lo.y, unused);
    Output.InterlockedMin(24, lo.z, unused);
    Output.InterlockedMax(28, hi.x, unused);
    Output.InterlockedMax(32, hi.y, unused);
    Output.InterlockedMax(36, hi.z, unused);
    Output.InterlockedMin(60, uint(group), unused);
    Output.InterlockedMax(64, uint(group), unused);
  }
}
