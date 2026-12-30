// InspectMeshViews=5. Sample the current two frames only for active meshlet vertices of
// the known Costa palm. All indices come from the same base draw as the preceding survey.
// SPDX-License-Identifier: MIT

#include "wind_fade.hlsli"

struct Placement {
  uint prefab;
  float3 position;
  float4 q;
};
struct Primitive {
  uint4 head, data, unused, frames;
  uint4 padding[2];
  float4 sphere, speed, rate;
};
Buffer<uint2> Batch : register(t0);
Buffer<uint> Starts : register(t1);
StructuredBuffer<Placement> Points : register(t2);
StructuredBuffer<uint4> Meshlets : register(t3);
Buffer<uint> Vertices : register(t4);
StructuredBuffer<Primitive> Info : register(t5);
ByteAddressBuffer Animation : register(t6);
StructuredBuffer<uint> Indices : register(t7);
RWByteAddressBuffer Survey : register(u0);
cbuffer Globals : register(b0) { float4 Origin; };
cbuffer View : register(b1) { float4 Rows[174]; };
cbuffer Params : register(b2) { uint element; };

void Failed() { Survey.InterlockedAdd(56, 1); }

float3 Delta(uint2 pair) { return f16tof32(uint3(pair.x & 65535, pair.x >> 16, pair.y & 65535)); }

[numthreads(64, 1, 1)]
void Main(uint3 thread : SV_DispatchThreadID) {
  uint at = 64 + 64 * element;
  if (!(Survey.Load(40 + 4 * (element / 32)) & (1u << (element % 32)))) return;
  if (any(Survey.Load2(at) != uint2(0xfd778f3e, 0xa5196a80))) return;
  uint count = Survey.Load(8), base = Survey.Load(24), batch = Survey.Load(28);
  uint starts, capacity, points, stride, meshes, vertices, prefabs, bytes, ids;
  Starts.GetDimensions(starts);
  Batch.GetDimensions(capacity);
  Points.GetDimensions(points, stride);
  Meshlets.GetDimensions(meshes, stride);
  Vertices.GetDimensions(vertices);
  Info.GetDimensions(prefabs, stride);
  Animation.GetDimensions(bytes);
  Indices.GetDimensions(ids, stride);
  if (batch >= starts || points != 97 || prefabs != 6 || ids != 372433 || bytes != 8847360) {
    if (!thread.x) Failed();
    return;
  }
  uint first = Starts[batch];
  if (first >= capacity || count > capacity - first) {
    if (!thread.x) Failed();
    return;
  }
  for (uint i = thread.x; i < count; i += 4096) {
    uint2 item = Batch[first + i];
    if ((item.x >> 24) != base + element) continue;
    uint cp = item.y & 0xfffff, m = item.x & 0xffffff;
    if (cp >= points || m >= meshes) { Failed(); continue; }
    Placement placement = Points[cp];
    if ((placement.prefab & 0x3fffffff) != 3) continue;
    Primitive p = Info[3];
    if (((p.head.w >> 2) & 3) != 1 || p.frames.x != 12 ||
        p.frames.y != 2858 || p.data.x != 4454208 || p.data.y != 548736) { Failed(); continue; }
    float3 world = (placement.position + asfloat(Survey.Load3(at + 48))) + Origin.xyz;
    float3 away = world + Rotate(placement.q, p.sphere.xyz) - Rows[75].xyz;
    float weight = WindFade(away, float3(Rows[28].z, Rows[29].z, Rows[30].z), Rows[172].x, p.sphere.w, p.rate.w);
    if (!(weight > 0)) continue;
    float time = Rows[173].y * 59.9401 * p.speed.w + 3.5;
    if (!(time >= 0 && time < 2147483648.0)) { Failed(); continue; }
    uint b = (uint)time % 12, a = (b + 11) % 12;
    uint4 mesh = Meshlets[m];
    if (mesh.x > 256 || mesh.y > vertices || mesh.x > vertices - mesh.y) {
      Failed(); continue;
    }
    for (uint j = 0; j < mesh.x; ++j) {
      uint v = Vertices[mesh.y + j];
      if (v >= ids) { Failed(); continue; }
      uint id = Indices[v];
      if (id == 0xffffffff) continue;
      Survey.InterlockedAdd(48, 1);
      if (id >= p.frames.y) { Failed(); continue; }
      uint2 one = Animation.Load2(p.data.x + 16 * (a * p.frames.y + id));
      uint2 two = Animation.Load2(p.data.x + 16 * (b * p.frames.y + id));
      float distance = length(lerp(Delta(one), Delta(two), frac(time))) * weight;
      if (!(distance >= 0 && distance < 1000)) { Failed(); continue; }
      Survey.InterlockedAdd(52, 1);
      Survey.InterlockedMax(60, (uint)round(distance * 1000));
    }
  }
}
