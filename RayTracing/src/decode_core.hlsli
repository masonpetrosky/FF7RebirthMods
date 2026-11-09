// The decode's logic (docs/plan.md, stage 1), shared by capture_decode.hlsl (our copies, root descriptors) and
// game_survey.hlsl's base pass variant (the game's own tables). Per mesh, Size walks its run of cut entries in order,
// giving each entry its first triangle within the mesh and the mesh its triangle count; per entry, Decode writes the
// entry's triangles, three mesh-space positions each, at the mesh's base plus the entry's offset, and in the same slot
// of the UV soup its three vertices' first UVs (half2 each, as the game stores them; 0 where a vertex has none).
// Every index is checked against the sizes without overflow: an entry or meshlet out of range (or past the game's
// limits) is skipped and counted; a triangle with a vertex out of range is stored inactive (NaN positions: DXR
// builds leave it out).
// The includer defines, before including:
//   struct DecodeSizes { uint entry_count, meshlet_count, uvi_count, prim_count, vertex_count, mesh_count,
//                        soup_triangles, texcoord_count; };
//   uint4 LoadMeshlet(uint meshlet);  // vertex count, vertex offset, triangle count, triangle offset
//   uint LoadUvi(uint index); uint LoadPrim(uint index); uint3 LoadPosition(uint vertex);  // float bits
//   uint LoadTexcoord(uint vertex);  // vertex < texcoord_count: its first UV, two halves (u low)
//   uint2 LoadEntry(uint entry); uint2 LoadRun(uint mesh);  // (mesh, meshlet); (entry count, first entry)
//   uint LoadEntryOffset(uint entry); void StoreEntryOffset(uint entry, uint value);
//   uint LoadMeshBase(uint mesh); void StoreMeshTriangles(uint mesh, uint value);
//   void StoreTriangle(uint slot, uint3 a, uint3 b, uint3 c);  // slot < soup_triangles
//   void StoreTriangleUvs(uint slot, uint3 uvs);  // the same slot: the three vertices' LoadTexcoord
//   void AddCounter(uint which, uint value);  // 0 entries skipped, 1 inactive or dropped, 2 stored, 3 meshes skipped
// SPDX-License-Identifier: MIT

// The game's mesh shader runs 128 threads per meshlet, one vertex and one triangle each.
static const uint kMaxVertices = 128;
static const uint kMaxTriangles = 128;
static const uint kSkippedEntry = 0xFFFFFFFFu;
static const uint kNaN = 0x7FC00000u;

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
void DecodeEntry(DecodeSizes s, uint e, uint thread) {
  const uint2 entry = LoadEntry(e);
  uint2 run;
  uint4 m;
  // Only an entry Size placed: one inside its own mesh's run, so this capture wrote its offset.
  if (!ValidRun(s, entry.x, run) || e - run.y >= run.x || !ValidMeshlet(s, entry.y, m)) return;
  const uint within = LoadEntryOffset(e);
  if (within == kSkippedEntry) return;
  const uint mesh_base = LoadMeshBase(entry.x);
  const uint room = mesh_base <= s.soup_triangles && within <= s.soup_triangles - mesh_base
                        ? s.soup_triangles - mesh_base - within
                        : 0;
  const uint base = mesh_base + within;
  uint inactive = 0, stored = 0;
  for (uint i = thread; i < m.z; i += 64) {
    if (i >= room) {
      ++inactive;  // dropped: past the end of the soup
      continue;
    }
    const uint packed = LoadPrim(m.w + i);
    uint3 p[3];
    uint uv[3];
    bool ok = true;
    [unroll] for (uint k = 0; k < 3; ++k) {
      const uint local = (packed >> (10 * k)) & 1023u;
      const uint v = local < m.x ? LoadUvi(m.y + local) : kSkippedEntry;
      ok = ok && v < s.vertex_count;
      p[k] = v < s.vertex_count ? LoadPosition(v) : uint3(kNaN, kNaN, kNaN);
      uv[k] = v < s.texcoord_count ? LoadTexcoord(v) : 0u;
    }
    if (ok) {
      ++stored;
    } else {
      ++inactive;
      p[0] = p[1] = p[2] = uint3(kNaN, kNaN, kNaN);
    }
    StoreTriangle(base + i, p[0], p[1], p[2]);
    StoreTriangleUvs(base + i, uint3(uv[0], uv[1], uv[2]));
  }
  if (inactive != 0) AddCounter(1, inactive);
  if (stored != 0) AddCounter(2, stored);
}
