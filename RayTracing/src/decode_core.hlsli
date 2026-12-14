// The decode's logic (docs/plan.md, stage 1), shared by capture_decode.hlsl (our copies, root descriptors) and
// game_survey.hlsl's base pass variant (the game's own tables). Per mesh, Size walks its run of cut entries in order,
// giving each entry its first triangle within the mesh and the mesh its triangle count; per entry, Decode writes the
// entry's triangles, three mesh-space positions each, at the mesh's base plus the entry's offset, and in the same slot
// of the UV soup its three vertices' first UVs (half2 each, as the game stores them; 0 where a vertex has none).
// Every index is checked against the sizes without overflow: an entry or meshlet out of range (or past the game's
// limits) is skipped and counted; a triangle with a vertex out of range is stored inactive (NaN positions: DXR
// builds leave it out) with zero UVs.
// Build 3 (7c): the cut and the Size see the game's mesh pool earlier than the Decode does, and streaming may give a
// meshlet's slots to another mesh in between. So the Decode checks each meshlet against what they saw: a meshlet
// whose triangle count is not the one Size gave it has its sized range stored inactive, and a triangle with a vertex
// outside the meshlet's bounds (its culling sphere from our copy, twice the radius plus kBoundsMargin) is stored
// inactive; both are counted stale (counter 4), and the CPU drops a decode with any.
// The includer defines, before including:
//   struct DecodeSizes { uint entry_count, meshlet_count, uvi_count, prim_count, vertex_count, mesh_count,
//                        soup_triangles, texcoord_count; };
//   uint4 LoadMeshlet(uint meshlet);  // vertex count, vertex offset, triangle count, triangle offset
//   uint LoadUvi(uint index); uint LoadPrim(uint index); uint3 LoadPosition(uint vertex);  // float bits
//   uint LoadTexcoord(uint vertex);  // vertex < texcoord_count: its first UV, two halves (u low)
//   uint2 LoadEntry(uint entry); uint2 LoadRun(uint mesh);  // (mesh, meshlet); (entry count, first entry)
//   uint LoadEntryOffset(uint entry); void StoreEntryOffset(uint entry, uint value);
//   uint LoadMeshBase(uint mesh); void StoreMeshTriangles(uint mesh, uint value);
//   uint LoadMeshTriangles(uint mesh);  // Decode: the mesh's triangle count as Size stored it
//   float4 LoadMeshletBounds(uint meshlet);  // the culling sphere (mesh space; w < 0 or not finite: no bounds)
//   void StoreTriangle(uint slot, uint3 a, uint3 b, uint3 c);  // slot < soup_triangles
//   void StoreTriangleUvs(uint slot, uint3 uvs);  // the same slot: the three vertices' LoadTexcoord
//   void AddCounter(uint which, uint value);  // 0 entries skipped, 1 inactive or dropped, 2 stored, 3 meshes skipped,
//                                             // 4 stale (the meshlet changed since the cut or the Size),
//                                             // 5 entries sized past one meshlet (sizes not this cut's)
// SPDX-License-Identifier: MIT

// The game's mesh shader runs 128 threads per meshlet, one vertex and one triangle each.
static const uint kMaxVertices = 128;
static const uint kMaxTriangles = 128;
static const uint kSkippedEntry = 0xFFFFFFFFu;
static const uint kNaN = 0x7FC00000u;
static const float kBoundsMargin = 20;  // cm: on Kalm every vertex lies within 1.28 radii of its meshlet's sphere

// The meshlet record when the meshlet and its vertex and triangle ranges lie within the arrays and the game's limits.
bool ValidMeshlet(DecodeSizes s, uint meshlet, out uint4 m) {
  m = uint4(0, 0, 0, 0);
  if (meshlet >= s.meshlet_count) return false;
  m = LoadMeshlet(meshlet);
  return m.x <= kMaxVertices && m.z <= kMaxTriangles && m.y <= s.uvi_count && m.x <= s.uvi_count - m.y &&
         m.w <= s.prim_count && m.z <= s.prim_count - m.w;
}

// The mesh's run (entry count, first entry) when the mesh and its run lie within the entries.
bool ValidRun(DecodeSizes s, uint mesh, out uint2 run) {
  run = uint2(0, 0);
  if (mesh >= s.mesh_count) return false;
  run = LoadRun(mesh);
  return run.y <= s.entry_count && run.x <= s.entry_count - run.y;
}

void SizeMesh(DecodeSizes s, uint mesh) {
  uint2 run;
  if (!ValidRun(s, mesh, run)) {
    StoreMeshTriangles(mesh, 0);
    AddCounter(3, 1);
    return;
  }
  uint total = 0, skipped = 0;
  for (uint j = 0; j < run.x; ++j) {
    const uint e = run.y + j;
    const uint2 entry = LoadEntry(e);
    uint4 m;
    if (entry.x != mesh || !ValidMeshlet(s, entry.y, m)) {
      StoreEntryOffset(e, kSkippedEntry);
      ++skipped;
      continue;
    }
    StoreEntryOffset(e, total);
    total += m.z;
  }
  StoreMeshTriangles(mesh, total);
  if (skipped != 0) AddCounter(0, skipped);
}

// Called by all 64 threads of one group (`thread` 0-63) for entry e < entry_count; every early return depends on e
// only, so it is the same for the whole group.
// The triangles Size gave entry e of a mesh's run (placed at `within`): up to the run's next placed entry, or to the
// mesh's total after its last.
uint SizedTriangles(uint mesh, uint2 run, uint e, uint within) {
  uint end = LoadMeshTriangles(mesh);
  for (uint f = e + 1; f < run.y + run.x; ++f) {
    const uint offset = LoadEntryOffset(f);
    if (offset != kSkippedEntry) {
      end = offset;
      break;
    }
  }
  return end >= within ? end - within : 0;
}

// Whether a vertex (float bits) lies within the meshlet's bounds: no farther than twice the radius plus kBoundsMargin
// from the centre (a vertex not finite never does). Without bounds every vertex does.
bool WithinBounds(float4 bounds, uint3 p) {
  if (!(all(isfinite(bounds)) && bounds.w >= 0)) return true;
  const float3 d = asfloat(p) - bounds.xyz;
  const float limit = 2 * bounds.w + kBoundsMargin;
  return dot(d, d) <= limit * limit;
}

// For GPU reports run the loop twice, for indices then positions. Each triangle's UV slot holds
// its three vertex indices. All-ones means no vertex. The barriers between steps make the indices visible.
// Each step is a compile-time constant, so a later step never has to fetch the game's earlier streams again.
static const uint kTogether = 0, kIndices = 1, kPositions = 2, kUvs = 3, kPublish = 4, kInspect = 5, kOwned = 6;

void DecodeEntry(DecodeSizes s, uint e, uint thread, uint step = kTogether) {
  const bool first = step == kTogether || step == kIndices;
  const uint2 entry = LoadEntry(e);
  uint2 run;
  // Only an entry Size placed: one inside its own mesh's run, so this capture wrote its offset.
  if (!ValidRun(s, entry.x, run) || e - run.y >= run.x) return;
  const uint within = LoadEntryOffset(e);
  if (within == kSkippedEntry) return;
  const uint mesh_base = LoadMeshBase(entry.x);
  const uint room = mesh_base <= s.soup_triangles && within <= s.soup_triangles - mesh_base
                        ? s.soup_triangles - mesh_base - within
                        : 0;
  const uint base = mesh_base + within;
  const uint sized = SizedTriangles(entry.x, run, e, within);
  // An entry is one meshlet, so Size gave it at most kMaxTriangles. More: the arena's sizes are not this cut's (an
  // older generation's, or a region given to another since), and its range would run over other entries' and meshes'
  // triangles. Such a stale loop could run to the end of the soup for each entry. Nothing is written here.
  // The entry counts stale (the CPU drops the decode) and apart (counter 5).
  if (sized > kMaxTriangles) {
    if (first && thread == 0) {
      AddCounter(4, 1);
      AddCounter(5, 1);
    }
    return;
  }
  uint4 m = 0;
  if (first && (!ValidMeshlet(s, entry.y, m) || m.z != sized)) {
    // The meshlet changed since Size. In the split path let the next steps write inactive positions and UVs
    // from missing indices. Count the stale triangles only here.
    for (uint i = thread; i < sized && i < room; i += 64) {
      if (step == kTogether)
        StoreTriangle(base + i, uint3(kNaN, kNaN, kNaN), uint3(kNaN, kNaN, kNaN), uint3(kNaN, kNaN, kNaN));
      StoreTriangleUvs(base + i, step == kTogether ? 0u : kSkippedEntry);
    }
    if (thread == 0 && sized != 0) AddCounter(4, sized);
    return;
  }
  uint inactive = 0, stored = 0, stale = 0;
  for (uint i = thread; i < sized; i += 64) {
    if (i >= room) {
      if (first) ++inactive;
      continue;
    }
    const uint slot = base + i;
    uint3 vertices;
    if (first) {
      const uint packed = LoadPrim(m.w + i);
      [unroll] for (uint k = 0; k < 3; ++k) {
        const uint local = (packed >> (10 * k)) & 1023u;
        vertices[k] = local < m.x ? LoadUvi(m.y + local) : kSkippedEntry;
      }
      // UV views can be larger than the position stream. Once a triangle is inactive,
      // discard all three indices before either decode path can use them for UV loads.
      if (any(vertices >= s.vertex_count)) {
        ++inactive;
        vertices = kSkippedEntry;
      }
      if (step == kIndices) {
        StoreTriangleUvs(slot, vertices);
        continue;
      }
    } else {
      vertices = LoadTriangleIndices(slot);
    }
    {
      uint3 p[3];
      bool ok = all(vertices < s.vertex_count);
      if (ok) {
        [unroll] for (uint k = 0; k < 3; ++k) p[k] = LoadPosition(vertices[k]);
        const float4 bounds = LoadMeshletBounds(entry.y);
        if (!(WithinBounds(bounds, p[0]) && WithinBounds(bounds, p[1]) && WithinBounds(bounds, p[2]))) {
          ++stale;
          ok = false;
          vertices = kSkippedEntry;
          if (step == kPositions) StoreTriangleUvs(slot, vertices);
        } else {
          ++stored;
        }
      }
      if (!ok) p[0] = p[1] = p[2] = uint3(kNaN, kNaN, kNaN);
      StoreTriangle(slot, p[0], p[1], p[2]);
    }
    if (step == kTogether) {
      uint3 uv = 0;
      [unroll] for (uint k = 0; k < 3; ++k) {
        [branch] if (vertices[k] < s.texcoord_count) uv[k] = LoadTexcoord(vertices[k]);
      }
      StoreTriangleUvs(slot, uv);
    }
  }
  if (inactive != 0) AddCounter(1, inactive);
  if (stored != 0) AddCounter(2, stored);
  if (stale != 0) AddCounter(4, stale);
}
