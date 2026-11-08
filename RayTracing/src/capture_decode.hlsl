// Environment capture, the decode: the triangles of the cut's meshlets, three mesh-space positions each, into one
// "triangle soup" buffer that BLAS builds read directly (docs/plan.md, stage 1 environment capture design). Reads our
// raw copies of a rendering group's mesh data, laid out as the game's mesh shader reads them (docs/recon.md "The
// environment's mesh shader, decoded"): Meshlets {vertex count, vertex offset, triangle count, triangle offset},
// PrimitiveIndices (three 10-bit meshlet-local indices per triangle), UniqueVertexIndices, Positions (float3).
// The work comes from the cut (capture_cut.hlsl): (mesh, meshlet) entries, each mesh's run contiguous.
// Two passes, because a BLAS build needs its triangle count on the CPU:
//   Size:   one thread per mesh: walks its run in order, giving every entry its first triangle within the mesh, and
//           writes the mesh's triangle count. The counts are read back and the CPU places the meshes (MeshBase).
//   Decode: one group of 64 threads per entry writes its triangles at MeshBase[mesh] + the entry's offset.
// Root descriptors have no bounds checks, so every index is checked against the copies' sizes without overflow:
// an entry or meshlet out of range (or past the game's limits) is skipped and counted; a triangle with a vertex out
// of range is stored inactive (NaN positions: DXR builds leave it out) and counted.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Meshlets : register(t0);             // 16 bytes per meshlet
ByteAddressBuffer UniqueVertexIndices : register(t1);  // uint each
ByteAddressBuffer PrimitiveIndices : register(t2);     // uint per triangle
ByteAddressBuffer Positions : register(t3);            // float3 per vertex
ByteAddressBuffer Entries : register(t4);              // the cut's uint2 (mesh, meshlet) per entry
ByteAddressBuffer Runs : register(t5);                 // the cut's 16 bytes per mesh: entry count, first entry, ...
ByteAddressBuffer MeshBase : register(t6);             // Decode: uint per mesh, its first triangle in the soup

RWByteAddressBuffer MeshTriangles : register(u0);  // Size: uint per mesh
RWByteAddressBuffer EntryOffsets : register(u1);   // Size: uint per entry, first triangle within its mesh (~0: skipped)
RWByteAddressBuffer Soup : register(u2);           // Decode: 36 bytes per triangle
// 0 entries skipped, 4 triangles stored inactive or dropped (no room), 8 triangles stored, 12 meshes skipped.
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
};

// The game's mesh shader runs 128 threads per meshlet, one vertex and one triangle each.
static const uint kMaxVertices = 128;
static const uint kMaxTriangles = 128;
static const uint kSkipped = 0xFFFFFFFFu;
static const uint kNaN = 0x7FC00000u;

// The meshlet record when the meshlet and its vertex and triangle ranges lie within the copies and the game's limits.
bool ValidMeshlet(uint meshlet, out uint4 m) {
  m = uint4(0, 0, 0, 0);
  if (meshlet >= meshlet_count) return false;
  m = Meshlets.Load4(meshlet * 16);
  return m.x <= kMaxVertices && m.z <= kMaxTriangles && m.y <= uvi_count && m.x <= uvi_count - m.y &&
         m.w <= prim_count && m.z <= prim_count - m.w;
}

// The mesh's run (entry count, first entry) when the mesh and its run lie within the copies.
bool ValidRun(uint mesh, out uint2 run) {
  run = uint2(0, 0);
  if (mesh >= mesh_count) return false;
  run = Runs.Load2(mesh * 16);
  return run.y <= entry_count && run.x <= entry_count - run.y;
}

[numthreads(1, 1, 1)] void ClearCounters() { Counters.Store4(0, uint4(0, 0, 0, 0)); }

[numthreads(64, 1, 1)] void Size(uint3 thread : SV_DispatchThreadID) {
  const uint mesh = thread.x;
  if (mesh >= mesh_count) return;
  uint previous;
  uint2 run;
  if (!ValidRun(mesh, run)) {
    MeshTriangles.Store(mesh * 4, 0);
    Counters.InterlockedAdd(12, 1, previous);
    return;
  }
  uint total = 0, skipped = 0;
  for (uint j = 0; j < run.x; ++j) {
    const uint e = run.y + j;
    const uint2 entry = Entries.Load2(e * 8);
    uint4 m;
    if (entry.x != mesh || !ValidMeshlet(entry.y, m)) {
      EntryOffsets.Store(e * 4, kSkipped);
      ++skipped;
      continue;
    }
    EntryOffsets.Store(e * 4, total);
    total += m.z;
  }
  MeshTriangles.Store(mesh * 4, total);
  if (skipped != 0) Counters.InterlockedAdd(0, skipped, previous);
}

[numthreads(64, 1, 1)] void Decode(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint e = group.y * groups_x + group.x;
  if (e >= entry_count) return;
  const uint2 entry = Entries.Load2(e * 8);
  uint2 run;
  uint4 m;
  // Only an entry Size placed: one inside its own mesh's run, so this capture wrote its offset.
  if (!ValidRun(entry.x, run) || e - run.y >= run.x || !ValidMeshlet(entry.y, m)) return;
  const uint within = EntryOffsets.Load(e * 4);
  if (within == kSkipped) return;
  const uint mesh_base = MeshBase.Load(entry.x * 4);
  const uint room =
      mesh_base <= soup_triangles && within <= soup_triangles - mesh_base ? soup_triangles - mesh_base - within : 0;
  const uint base = mesh_base + within;
  uint inactive = 0, stored = 0;
  for (uint i = thread.x; i < m.z; i += 64) {
    if (i >= room) {
      ++inactive;  // dropped: past the end of the soup
      continue;
    }
    const uint packed = PrimitiveIndices.Load((m.w + i) * 4);
    uint3 p[3];
    bool ok = true;
    [unroll] for (uint k = 0; k < 3; ++k) {
      const uint local = (packed >> (10 * k)) & 1023u;
      const uint v = local < m.x ? UniqueVertexIndices.Load((m.y + local) * 4) : kSkipped;
      ok = ok && v < vertex_count;
      p[k] = v < vertex_count ? Positions.Load3(v * 12) : uint3(kNaN, kNaN, kNaN);
    }
    if (ok) {
      ++stored;
    } else {
      ++inactive;
      p[0] = p[1] = p[2] = uint3(kNaN, kNaN, kNaN);
    }
    const uint at = (base + i) * 36;
    Soup.Store3(at, p[0]);
    Soup.Store3(at + 12, p[1]);
    Soup.Store3(at + 24, p[2]);
  }
  uint previous;
  if (inactive != 0) Counters.InterlockedAdd(4, inactive, previous);
  if (stored != 0) Counters.InterlockedAdd(8, stored, previous);
}
