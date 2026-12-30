// Environment capture, the decode over our own copies (the offline tests' path; in game the same logic runs through
// the game's tables, game_survey.hlsl): the triangles of the cut's meshlets, three mesh-space positions each, into
// one "triangle soup" buffer that BLAS builds read directly (docs/plan.md, stage 1). Reads raw copies of a rendering
// group's mesh data, laid out as the game's mesh shader reads them (docs/recon.md "The environment's mesh shader,
// decoded"), and the cut's (mesh, meshlet) entries, each mesh's run contiguous (capture_cut.hlsl).
// Two passes, because a BLAS build needs its triangle count on the CPU:
//   Size:   one thread per mesh (decode_core.hlsli SizeMesh). The counts are read back and the CPU places the meshes.
//   Decode: one group of 64 threads per entry (DecodeEntry), at MeshBase[mesh] + the entry's offset.
// Root descriptors have no bounds checks, so every index is checked against the copies' sizes (decode_core.hlsli).
// This path copies no UVs: it writes none (texcoord_count 0); the game's path does (game_survey.hlsl).
// SPDX-License-Identifier: MIT

ByteAddressBuffer Meshlets : register(t0);             // 16 bytes per meshlet
ByteAddressBuffer UniqueVertexIndices : register(t1);  // uint each
ByteAddressBuffer PrimitiveIndices : register(t2);     // uint per triangle
ByteAddressBuffer Positions : register(t3);            // float3 per vertex
ByteAddressBuffer Entries : register(t4);              // the cut's uint2 (mesh, meshlet) per entry
ByteAddressBuffer Runs : register(t5);                 // the cut's 16 bytes per mesh: entry count, first entry, ...
ByteAddressBuffer MeshBase : register(t6);             // Decode: uint per mesh, its first triangle in the soup
ByteAddressBuffer CullData : register(t7);             // 68 bytes per meshlet: +0 its culling sphere (build 3 (7c))

RWByteAddressBuffer MeshTriangles : register(u0);  // Size: uint per mesh
RWByteAddressBuffer EntryOffsets : register(u1);   // Size: uint per entry, first triangle within its mesh (~0: skipped)
RWByteAddressBuffer Soup : register(u2);           // Decode: 36 bytes per triangle
// 0 entries skipped, 4 triangles stored inactive or dropped (no room), 8 triangles stored, 12 meshes skipped, 16
// triangles stale, 20 entries sized past one meshlet (decode_core.hlsli); 32 bytes.
RWByteAddressBuffer Counters : register(u3);

cbuffer Constants : register(b0) {
  uint entry_count;
  uint meshlet_count;
  uint uvi_count;
  uint prim_count;
  uint vertex_count;    // whole float3s in Positions
  uint mesh_count;
  uint soup_triangles;  // Decode: the soup's size
  uint groups_x;        // Decode: groups per row of the dispatch
  uint cull_count;      // meshlets with a record in CullData (0: no bounds)
};

struct DecodeSizes {
  uint entry_count, meshlet_count, uvi_count, prim_count, vertex_count, mesh_count, soup_triangles, texcoord_count;
};

DecodeSizes Sizes() {
  DecodeSizes s;
  s.entry_count = entry_count;
  s.meshlet_count = meshlet_count;
  s.uvi_count = uvi_count;
  s.prim_count = prim_count;
  s.vertex_count = vertex_count;
  s.mesh_count = mesh_count;
  s.soup_triangles = soup_triangles;
  s.texcoord_count = 0;
  return s;
}

uint4 LoadMeshlet(uint meshlet) { return Meshlets.Load4(meshlet * 16); }
uint LoadUvi(uint index) { return UniqueVertexIndices.Load(index * 4); }
uint LoadPrim(uint index) { return PrimitiveIndices.Load(index * 4); }
uint3 LoadPosition(uint vertex) { return Positions.Load3(vertex * 12); }
uint LoadTexcoord(uint vertex) { return 0; }
uint2 LoadEntry(uint entry) { return Entries.Load2(entry * 8); }
uint2 LoadRun(uint mesh) { return Runs.Load2(mesh * 16); }
uint LoadEntryOffset(uint entry) { return EntryOffsets.Load(entry * 4); }
void StoreEntryOffset(uint entry, uint value) { EntryOffsets.Store(entry * 4, value); }
uint LoadMeshBase(uint mesh) { return MeshBase.Load(mesh * 4); }
void StoreMeshTriangles(uint mesh, uint value) { MeshTriangles.Store(mesh * 4, value); }
uint LoadMeshTriangles(uint mesh) { return MeshTriangles.Load(mesh * 4); }
float4 LoadMeshletBounds(uint meshlet) {
  return meshlet < cull_count ? asfloat(CullData.Load4(meshlet * 68)) : float4(0, 0, 0, -1);
}
void StoreTriangle(uint slot, uint3 a, uint3 b, uint3 c) {
  const uint at = slot * 36;
  Soup.Store3(at, a);
  Soup.Store3(at + 12, b);
  Soup.Store3(at + 24, c);
}
void StoreTriangleUvs(uint slot, uint3 uvs) {}
uint3 LoadTriangleIndices(uint slot) { return 0; }  // this pass always uses kTogether
void AddCounter(uint which, uint value) {
  uint previous;
  Counters.InterlockedAdd(which * 4, value, previous);
}

#include "capture/decode_core.hlsli"

[numthreads(1, 1, 1)] void ClearCounters() {
  Counters.Store4(0, uint4(0, 0, 0, 0));
  Counters.Store4(16, uint4(0, 0, 0, 0));
}

[numthreads(64, 1, 1)] void Size(uint3 thread : SV_DispatchThreadID) {
  if (thread.x < mesh_count) SizeMesh(Sizes(), thread.x);
}

[numthreads(64, 1, 1)] void Decode(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint e = group.y * groups_x + group.x;
  if (e < entry_count) DecodeEntry(Sizes(), e, thread.x);
}
