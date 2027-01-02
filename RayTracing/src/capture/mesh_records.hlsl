// Per mesh of a generation in use, its record for ray queries (alpha.hlsli; docs/plan.md, stage 0 "Foliage and other
// masked materials", design 3): the UV soup slot of its first triangle (the mesh's base through the soup map) and
// its mask record (the group's mask table at the mesh's material, MeshInfo +0; 0 without a table, or past it); and in
// AlbedoRecords its albedo record (stage 4: the group's albedo table at the same material, the same way).
// Written whenever the generation or the group's masks or albedo change. A mesh without a tile (its record's kind 0 or
// 1) keeps the colour learned where it was seen (learned_albedo.hlsli) until its tile comes, except at the generation's
// first writing (its records may have been another's). Every offset the CPU gives is checked against the buffers'
// sizes.
// SPDX-License-Identifier: MIT

#include "capture/soup_map.hlsli"

ByteAddressBuffer MeshInfos : register(t0);        // our copy: 112 bytes per mesh
RWByteAddressBuffer Records : register(u0);        // uint2 per mesh
RWByteAddressBuffer Arena : register(u1);          // the work arena: the generation's mesh bases, the group's tables
RWByteAddressBuffer AlbedoRecords : register(u2);  // uint per mesh, indexed as Records

cbuffer Constants : register(b0) {
  uint mesh_count;
  uint mesh_base_offset;  // in Arena: uint per mesh
  uint table_offset;      // in Arena: the mask table, 4096 records; ~0 none
  uint records_first;     // in Records: the generation's first record
  uint records_count;     // Records' size in records (AlbedoRecords' too)
  uint arena_bytes;
  uint mesh_infos_count;  // meshes in our copy
  uint albedo_offset;     // in Arena: the albedo table, 4096 records; ~0 none
  uint fresh;             // 1: the generation's records written for the first time
  uint detail_mesh;       // source material for the extra grass cuts, or ~0
  uint4 soup_pieces[kSoupPieces / 2];  // the generation's soup map, two pieces a row
};

// The record at `material` of a table of 4096 in the arena (0 without the table); a claim in flight is not captured.
uint TableRecord(uint table, uint material) {
  const bool ok = table != 0xFFFFFFFFu && table <= arena_bytes && 4096 <= (arena_bytes - table) / 4 && material < 4096;
  const uint record = ok ? Arena.Load(table + material * 4) : 0;
  return (record >> 30) == 2 ? 0 : record;
}

[numthreads(64, 1, 1)] void Main(uint3 thread : SV_DispatchThreadID) {
  const uint m = thread.x;
  if (m >= mesh_count || records_first > records_count || m >= records_count - records_first) return;
  [unroll] for (uint i = 0; i < kSoupPieces; ++i)
    s_soup_map[i] = (i & 1) == 0 ? soup_pieces[i >> 1].xy : soup_pieces[i >> 1].zw;
  const bool base_ok = mesh_base_offset <= arena_bytes && m < (arena_bytes - mesh_base_offset) / 4;
  const uint base = base_ok ? Arena.Load(mesh_base_offset + m * 4) : 0;
  const uint source = m < mesh_infos_count ? m : detail_mesh;
  const uint material = source < mesh_infos_count ? MeshInfos.Load(source * 112) : 0xFFFFFFFFu;
  Records.Store2((records_first + m) * 8, uint2(SoupSlot(base), TableRecord(table_offset, material)));
  const uint albedo = TableRecord(albedo_offset, material), before = AlbedoRecords.Load((records_first + m) * 4);
  const bool keep = fresh == 0 && (albedo >> 30) < 2 && (before >> 30) < 2 && (before & 0x20000000u) != 0;
  AlbedoRecords.Store((records_first + m) * 4, keep ? (albedo & 0xC0000000u) | (before & 0x3FFFFFFFu) : albedo);
}
