// Per mesh of a generation in use, its record for ray queries (alpha.hlsli; docs/plan.md, stage 0 "Foliage and other
// masked materials", design 3): the UV soup slot of its first triangle (the generation's first + the mesh's base) and
// its mask record (the group's mask table at the mesh's material, MeshInfo +0; 0 without a table, or past it).
// Written whenever the generation or the group's masks change. Every offset the CPU gives is checked against the
// buffers' sizes.
// SPDX-License-Identifier: MIT

ByteAddressBuffer MeshInfos : register(t0);  // our copy: 112 bytes per mesh
RWByteAddressBuffer Records : register(u0);  // uint2 per mesh
RWByteAddressBuffer Arena : register(u1);    // the work arena: the generation's mesh bases, the group's mask table

cbuffer Constants : register(b0) {
  uint mesh_count;
  uint soup_first;        // the generation's first soup slot
  uint mesh_base_offset;  // in Arena: uint per mesh
  uint table_offset;      // in Arena: 4096 records; ~0 none
  uint records_first;     // in Records: the generation's first record
  uint records_count;     // Records' size in records
  uint arena_bytes;
  uint mesh_infos_count;  // meshes in our copy
};

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const uint m = thread.x;
  if (m >= mesh_count || records_first > records_count || m >= records_count - records_first) return;
  const bool base_ok = mesh_base_offset <= arena_bytes && m < (arena_bytes - mesh_base_offset) / 4;
  const uint base = base_ok ? Arena.Load(mesh_base_offset + m * 4) : 0;
  const uint material = m < mesh_infos_count ? MeshInfos.Load(m * 112) : 0xFFFFFFFFu;
  const bool table_ok = table_offset != 0xFFFFFFFFu && table_offset <= arena_bytes &&
                        4096 <= (arena_bytes - table_offset) / 4 && material < 4096;
  uint mask = table_ok ? Arena.Load(table_offset + material * 4) : 0;
  if ((mask >> 30) == 2) mask = 0;  // claimed by a round in flight: not captured yet
  Records.Store2((records_first + m) * 8, uint2(soup_first + base, mask));
}
