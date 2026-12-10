// Characters and props (docs/plan.md, "Stage 1 in game: characters and props"): the geometry of one section of a
// skinned or GPU scene draw, read from the game's own buffers, and its TLAS instances. What the game's descriptors
// and constant buffers hold is copied first, at the close of the list that drew it, into a staging slot of ours
// (build 3 (5b): another list's descriptors may be handed out again by the time a later list runs; build 3 (5c): its
// constant buffers' memory too), and read from there. A slot: a 16-byte header {stamp, the rows or instances there},
// the draw's View_PreViewTranslation (16 bytes), then a character's Primitive LocalToWorld (64) and bone rows (16
// each), or a prop's instances' LocalToWorld rows (64 each):
//   StageBones        a thread per row: a character's BoneMatrices (through the game's descriptor), as many rows as its
//                     view holds up to stage_rows; the first thread the header, the translation (View) and the
//                     LocalToWorld (Primitive; NaN rows when the draw has none: stage_flags kNoPrimitive).
//   StageScene        a thread per instance of a GPU scene draw: its primitive ID (InstanceData, uint32 apart by
//                     id_stride) and that primitive's LocalToWorld from the GPU scene (rows 28 id .. 28 id + 3, through
//                     the game's descriptor; NaN rows for an ID out of range); the first thread the header and the
//                     translation.
//   Geometry          a thread per triangle: the section's three indices (16 or 32 bits, from IndexData at
//                     index_byte_offset) and their positions (float3, PositionData) plus base_vertex; for a character
//                     skinned with its staged bones (four or eight influences: Unreal 4.26's GPU skin vertex factory,
//                     rows 4 b .. 4 b + 3, .xyz, the translation in the fourth); the triangle goes to the soup in mesh
//                     space (36 bytes). Every index, vertex and bone row is checked: a triangle with a vertex out of
//                     range is stored inactive (NaN), a bone row out of range is left out, and both are counted, with
//                     the rows the bones' view holds (which the next staging of the section allocates). A slot without
//                     the stamp expected (its list has not run: it was submitted after this one) leaves the soup as
//                     it was, or for a first build (stage_flags kFresh) stores the bind pose, so no stale bones reach
//                     a section. The first 64 triangles' indices and unskinned positions make the section's
//                     fingerprint. A masked section (uv_stride not 0) also stores each triangle's three UVs of its
//                     first UV channel (half2, from Uvs) in SoupUv at the same slot (12 bytes), for the alpha test.
//   ClearCounters     index_count dwords of Counters from counters_offset to 0 (the counters accumulate with atomics, so
//                     a section's are cleared before its geometry pass runs again).
//   BatchInstances    a batch's instances (build 3 (5c)), one thread an instance: its item (Items, kItemBytes each, by a
//                     binary search over their first instances), then a character's instance from its slot's
//                     LocalToWorld and translation, as the game's vertex shader places it, or a prop's from its
//                     instance's rows and the translation; an item whose slot lacks its stamp, or a NaN row, is never
//                     hit (mask 0). An item's first thread writes its section's mesh record and albedo record at
//                     its InstanceID (kItemRecord), or a character's, a geometry each from there.
//   CopyMask          a thread per word of a mask slot: the section's mask (Material_Texture2D_5, through the game's
//                     descriptor, at its list's close) on a kMaskGrid x kMaskGrid grid, a texel kept where the red
//                     sampled bilinearly at the cell's centre, at the mip nearest kMaskGrid texels across, is at least
//                     one half, as the game's shadow pass keeps it (docs/recon.md, "What casts the game's shadows").
// Instances are D3D12_RAYTRACING_INSTANCE_DESCs (64 bytes) written to Instances at instance_first. Geometry is
// compiled twice: SKINNED 1 for characters, 0 for props (which then never refer to the skin or the bones).
// SPDX-License-Identifier: MIT

#include "view_layout.h"

ByteAddressBuffer IndexData : register(t0);     // the game's index buffer, from a 4-byte aligned address
ByteAddressBuffer PositionData : register(t1);  // the game's vertex buffer 0 (12 bytes a vertex)
ByteAddressBuffer SkinData : register(t2);      // characters: vertex buffer 3; props: their instances' primitive IDs
Buffer<float4> BoneMatrices : register(t3);     // characters, through the game's own descriptor
StructuredBuffer<float4> Scene : register(t4);  // props: View_PrimitiveSceneData, through the game's own descriptor
ByteAddressBuffer Uvs : register(t5);           // masked sections: the first UV channel (half2, uv_stride apart)
Texture2D<float4> MaskTexture : register(t6);   // CopyMask: the section's mask, through the game's own descriptor
ByteAddressBuffer Staged : register(t7);        // our staging ring, as StageBones and StageScene wrote it
ByteAddressBuffer Items : register(t8);         // Instances: the batch's items (kItemBytes each), written by the CPU
SamplerState MaskSampler : register(s0);        // bilinear, wrapping

cbuffer Primitive : register(b0) {  // StageBones: the draw's Primitive
  float4 LocalToWorld[4];  // rows: x, y, z, translation
};
cbuffer View : register(b1) {  // StageBones, StageScene: the draw's View
  float4 ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION + 1];  // up to View_PreViewTranslation (view_layout.h)
};

RWByteAddressBuffer Soup : register(u0);       // 36 bytes a triangle
RWByteAddressBuffer Instances : register(u1);  // 64 bytes an instance
RWByteAddressBuffer Counters : register(u2);   // at counters_offset: fingerprint (two words), inactive, bones out
RWByteAddressBuffer SoupUv : register(u3);     // 12 bytes a triangle: three half2 UVs
RWByteAddressBuffer Masks : register(u4);      // the mask pool: kMaskSlotBytes a slot
RWByteAddressBuffer Records : register(u5);    // mesh records (uint2 each, alpha.hlsli)
RWByteAddressBuffer StageOut : register(u6);   // our staging ring, written at a list's close
RWByteAddressBuffer AlbedoRecords : register(u7);  // a mesh record's albedo record (uint each, albedo.hlsli)

cbuffer Constants : register(b2) {
  uint index_byte_offset;  // the section's first index within IndexData
  uint index_count;        // Instances: the items
  uint index_size;         // 2 or 4
  int base_vertex;
  uint vertex_count;       // vertices in PositionData (its view's size / 12)
  uint skin_stride;        // 0: no skinning (props)
  uint skin_layout;        // byte offsets of the indices, weights, extra indices, extra weights (0xFF: none)
  uint soup_first;         // the section's first triangle in the soup
  uint soup_triangles;     // the soup's size in triangles
  uint counters_offset;
  uint instance_first;     // Instances: the batch's block in Instances
  uint id_stride;          // props: bytes between primitive IDs
  uint instance_count;     // props; Instances: the batch's instances
  uint index_bytes;        // bytes readable in IndexData (root views have no bounds checks: every read is checked)
  uint skin_bytes;         // bytes readable in SkinData
  uint uv_stride;          // masked sections: bytes between a vertex's UVs in Uvs (0: no UVs)
  uint uv_bytes;           // bytes readable in Uvs
  uint mask_slot;          // CopyMask: the pool slot
  uint stage_offset;       // the draw's staging slot in Staged / StageOut (16-byte aligned: the header, then its rows)
  uint stage_stamp;        // its list's stamp
  uint stage_rows;         // the bone rows the slot holds (StageBones copies at most these)
  uint stage_flags;        // Geometry: kFresh when the section's BLAS is built from this pass (not refit);
                           // StageBones: kNoPrimitive when the draw has no Primitive buffer
};

static const uint kMaskGrid = 512, kMaskSlotBytes = 32768;  // draws.hpp, survey.hpp
static const uint kFresh = 1, kNoPrimitive = 1;
// A slot's parts (draws.hpp): the header, the translation, then a character's LocalToWorld and bones or a prop's rows.
static const uint kSlotTranslation = 16, kSlotLocalToWorld = 32, kSlotBones = 96, kSlotPropRows = 32;
// An item of Instances (draws.hpp InstanceItem): its first instance in the block, its instances, BLAS (low, high),
// InstanceID and mask, staging slot and stamp, flags (kItemCharacter, kItemRecord), mask record, first soup triangle,
// a character's record table and count, the albedo record.
static const uint kItemBytes = 64, kItemCharacter = 1, kItemRecord = 2, kCharacterRecordBytes = 12;
static const uint kMaxCharacterRecords = 256;  // a character's sections in one BLAS, at most (its records)
// Build 3 (7), after session 20's fault: what no character or prop has. Geometry (mesh space, cm): a character's
// vertex skinned more than kMaxSkinMove (100 m) from its bind pose, or an edge stretched past kMaxStretch times its
// bind pose's; a prop's vertex past kPropReach (10 km) from its origin, or an edge past kPropEdge (1 km).
// BatchInstances: a basis row of the transform shorter than kMinScale or longer than kMaxScale, or a translation past
// kMaxTranslation (1,000 km); a batch's guard list (draws.hpp kGuardBytes at counters_offset) counts those and keeps
// the first kGuardEntries instances' ring indices.
static const float kMaxSkinMove = 1e4, kMaxStretch = 10, kPropReach = 1e6, kPropEdge = 1e5;
static const float kMinScale = 1e-3, kMaxScale = 1e3, kMaxTranslation = 1e8;
static const uint kGuardEntries = 15;

float Square(float x) { return x * x; }

static const uint kNaN = 0x7FC00000u;

uint Hash(uint x) {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// The section's index i, or ~0 when it lies outside the readable bytes.
uint LoadIndex(uint i) {
  const uint at = index_byte_offset + i * index_size;
  if (at < index_byte_offset || (at & ~3u) > index_bytes - 4 || index_bytes < 4) return 0xFFFFFFFFu;
  const uint word = IndexData.Load(at & ~3u);
  return index_size == 4 ? word : ((at & 2u) != 0 ? word >> 16 : word & 0xFFFFu);
}

uint Byte(uint word, uint k) { return (word >> (8 * k)) & 0xFFu; }

#ifndef SKINNED
#define SKINNED 0
#endif

// Row r of the draw's staged bones (.xyz).
float3 BoneRow(uint r) { return asfloat(Staged.Load3(stage_offset + kSlotBones + 16 * r)); }

// The vertex skinned in mesh space with the `bone_count` rows staged (a character), or as it is (a prop). Counts bone
// rows out of range.
float3 Skin(uint vertex, float3 p, uint bone_count, inout uint bones_out) {
#if SKINNED
  if (skin_stride == 0) return p;
  const uint base = vertex * skin_stride;
  if (skin_bytes < skin_stride || base > skin_bytes - skin_stride) {
    ++bones_out;
    return p;  // no skin data for it: unskinned
  }
  float3 sum = 0;
  [unroll] for (uint set = 0; set < 2; ++set) {
    const uint index_at = (skin_layout >> (16 * set)) & 0xFFu, weight_at = (skin_layout >> (16 * set + 8)) & 0xFFu;
    if (index_at == 0xFFu) continue;
    const uint indices = SkinData.Load(base + index_at), weights = SkinData.Load(base + weight_at);
    [unroll] for (uint k = 0; k < 4; ++k) {
      const float w = Byte(weights, k) / 255.0;
      if (w == 0) continue;
      const uint row = 4 * Byte(indices, k);
      if (row + 3 >= bone_count) {
        ++bones_out;
        continue;
      }
      const float3 r0 = BoneRow(row), r1 = BoneRow(row + 1), r2 = BoneRow(row + 2), r3 = BoneRow(row + 3);
      sum += w * (p.x * r0 + p.y * r1 + p.z * r2 + r3);
    }
  }
  return sum;
#else
  return p;
#endif
}

[numthreads(64, 1, 1)] void Geometry(uint3 thread : SV_DispatchThreadID) {
  const uint t = thread.x, triangles = index_count / 3;
  if (t >= triangles || soup_first > soup_triangles || t >= soup_triangles - soup_first) return;
#if SKINNED
  // The draw's staged bones, if its list has run (the stamp): else the section stays as it was, or a first build
  // takes the bind pose.
  const uint2 header = Staged.Load2(stage_offset);
  const bool stale = header.x != stage_stamp;
  if (stale && (stage_flags & kFresh) == 0) return;
  const uint bone_count = stale ? 0 : min(header.y, stage_rows);
  if (t == 0 && !stale) Counters.Store(counters_offset + 16, header.y);  // the rows its view holds, for its next slot
#else
  const bool stale = false;
  const uint bone_count = 0;
#endif
  uint v[3];
  bool ok = true;
  [unroll] for (uint k = 0; k < 3; ++k) {
    const uint index = LoadIndex(3 * t + k);
    const int vertex = int(index) + base_vertex;
    ok = ok && index != 0xFFFFFFFFu && vertex >= 0 && uint(vertex) < vertex_count;
    v[k] = ok ? uint(vertex) : 0;
  }
  uint bones_out = 0;
  float3 p[3] = {float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0)};
  uint h = t < 64 ? Hash(t * 0x9E3779B9u + 1) : 0;
  bool sane = true;
  if (ok) {  // a vertex is read only when all three are in range
    float3 raw[3];
    [unroll] for (uint k = 0; k < 3; ++k) {
      raw[k] = asfloat(PositionData.Load3(v[k] * 12));
      if (t < 64)
        h = Hash(h ^ v[k] ^ asuint(raw[k].x) ^ Hash(asuint(raw[k].y) + 0x27D4EB2Fu) ^ Hash(asuint(raw[k].z) + 0x165667B1u));
      p[k] = stale ? raw[k] : Skin(v[k], raw[k], bone_count, bones_out);
    }
    // Session 20's fault (docs/plan.md, build 3 (7)): a triangle that is not one of the mesh's is stored inactive, and
    // counted apart: not finite; a character's skinned far from its bind pose (a vertex moved more than kMaxSkinMove,
    // or an edge more than kMaxStretch times its bind pose's plus a metre); a prop's past kPropReach from its origin or
    // with an edge past kPropEdge. (NaN fails every comparison.)
    [unroll] for (uint k = 0; k < 3; ++k) {
      const float3 e = p[(k + 1) % 3] - p[k];
      const float e2 = dot(e, e);
#if SKINNED
      const bool edge_ok = e2 <= 10000.0 || e2 <= Square(kMaxStretch * length(raw[(k + 1) % 3] - raw[k]) + 100);
      sane = sane && all(abs(p[k] - raw[k]) <= kMaxSkinMove) && edge_ok;
#else
      sane = sane && all(abs(p[k]) <= kPropReach) && e2 <= kPropEdge * kPropEdge;
#endif
    }
  }
  if (uv_stride != 0) {
    uint3 uv = uint3(0, 0, 0);
    if (ok) {
      [unroll] for (uint k = 0; k < 3; ++k) {
        const uint from = v[k] * uv_stride;
        uv[k] = uv_bytes >= 4 && from <= uv_bytes - 4 && from / uv_stride == v[k] ? Uvs.Load(from) : 0;
      }
    }
    SoupUv.Store3((soup_first + t) * 12, uv);
  }
  const uint at = (soup_first + t) * 36;
  if (ok && sane) {
    Soup.Store3(at, asuint(p[0]));
    Soup.Store3(at + 12, asuint(p[1]));
    Soup.Store3(at + 24, asuint(p[2]));
  } else {
    [unroll] for (uint k = 0; k < 9; ++k) Soup.Store(at + 4 * k, kNaN);  // inactive
  }
  uint previous;
  if (t < 64) {
    Counters.InterlockedAdd(counters_offset, h, previous);
    Counters.InterlockedXor(counters_offset + 4, Hash(h + 0x632BE5ABu), previous);
  }
  if (!ok) Counters.InterlockedAdd(counters_offset + 8, 1, previous);
  if (bones_out != 0) Counters.InterlockedAdd(counters_offset + 12, bones_out, previous);
  if (ok && !sane) Counters.InterlockedAdd(counters_offset + 20, 1, previous);
}

[numthreads(64, 1, 1)] void ClearCounters(uint3 thread : SV_DispatchThreadID) {
  if (thread.x < index_count) Counters.Store(counters_offset + 4 * thread.x, 0);
}

// The batch's instances (build 3 (5c)): instance_count of them at instance_first, index_count items in Items. Each is a
// D3D12_RAYTRACING_INSTANCE_DESC: the mesh-to-translated-world transform from LocalToWorld's rows and the translation
// (row vectors: t = p.x row0 + p.y row1 + p.z row2 + row3 + translation; DXR's 3x4 is for columns).
// D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE: the game's meshes wind their front faces counter-
// clockwise (group_instances.hlsl; tests/probes_test.cpp counts the faces the camera sees, characters' too).
static const uint kFrontCounterClockwise = 0x2;

[numthreads(64, 1, 1)] void BatchInstances(uint3 thread : SV_DispatchThreadID) {
  const uint t = thread.x;
  if (t >= instance_count || index_count == 0) return;
  // The last item whose first instance is at or before t (the items' first instances rise).
  uint lo = 0, hi = index_count - 1;
  while (lo < hi) {
    const uint mid = (lo + hi + 1) / 2;
    if (Items.Load(mid * kItemBytes) <= t) lo = mid; else hi = mid - 1;
  }
  const uint at = lo * kItemBytes;
  const uint4 a = Items.Load4(at), b = Items.Load4(at + 16), c = Items.Load4(at + 32);
  const uint first = a.x, count = a.y, id_mask = b.x, slot = b.y, stamp = b.z, flags = b.w;
  const uint item_record = c.x, item_soup_first = c.y, item_albedo = Items.Load(at + 48);
  const uint item_triangles = Items.Load(at + 52);
  const uint i = t - first;
  if (i >= count) return;  // past the item's instances (not written: the CPU counts exactly)
  // Its staged placement, if its list has run (the stamp): a character's LocalToWorld, or the prop instance's rows (its
  // primitive ID in range), and the draw's translation.
  const uint2 header = Staged.Load2(slot);
  const bool character = (flags & kItemCharacter) != 0;
  float4 rows[4] = {float4(0, 0, 0, 0), float4(0, 0, 0, 0), float4(0, 0, 0, 0), float4(0, 0, 0, 0)};
  bool ok = header.x == stamp && (character || i < header.y);
  float3 translation = float3(0, 0, 0);
  if (ok) {
    const uint from = slot + (character ? kSlotLocalToWorld : kSlotPropRows + 64 * i);
    [unroll] for (uint r = 0; r < 4; ++r) rows[r] = asfloat(Staged.Load4(from + 16 * r));
    ok = !isnan(rows[0].x);  // NaN rows: a prop's primitive ID out of range, a character without a Primitive
    translation = asfloat(Staged.Load3(slot + kSlotTranslation));
  }
  const uint index = instance_first + t;
  if (ok) {
    // Session 20's fault (build 3 (7)): a transform far from a rigid one (a basis row's length outside [kMinScale,
    // kMaxScale], a translation past kMaxTranslation, anything not finite: NaN fails every comparison) places
    // nothing, and goes in the batch's guard list.
    bool rigid = all(abs(rows[3].xyz) <= kMaxTranslation) && all(abs(translation) <= kMaxTranslation);
    [unroll] for (uint r = 0; r < 3; ++r) {
      const float scale = length(rows[r].xyz);
      rigid = rigid && scale >= kMinScale && scale <= kMaxScale;
    }
    if (!rigid) {
      ok = false;
      uint n;
      Counters.InterlockedAdd(counters_offset, 1, n);
      if (n < kGuardEntries) Counters.Store(counters_offset + 4 + 4 * n, index);
    }
  }
  if (!ok) {
    rows[0] = rows[1] = rows[2] = rows[3] = float4(0, 0, 0, 0);
    translation = float3(0, 0, 0);
  }
  [unroll] for (uint r = 0; r < 3; ++r)
    Instances.Store4(index * 64 + 16 * r,
                     asuint(float4(rows[0][r], rows[1][r], rows[2][r], rows[3][r] + translation[r])));
  Instances.Store(index * 64 + 48, ok ? id_mask : 0);  // InstanceID, InstanceMask (0: never hit)
  // The game's winding; the contribution to the hit group index (no ray here uses hit groups) 1 on a character's
  // instance (scene_rays.hlsli, DynamicSurfaceKind), on a prop's its section's triangles over bit 0 (stage 7 item 6:
  // glow.hlsl measures a glowing one by them).
  Instances.Store(index * 64 + 52,
                  (kFrontCounterClockwise << 24) | (character ? 1u : min(item_triangles, 0x7FFFFFu) << 1));
  Instances.Store2(index * 64 + 56, a.zw);             // the BLAS
  // A section's mesh record, at its InstanceID: its first triangle's UV soup slot and its mask's record (0: opaque);
  // and its albedo record beside it (stage 4).
  const uint record = id_mask & 0xFFFFFFu;
  if (i == 0 && (flags & kItemRecord) != 0) {
    Records.Store2(record * 8, uint2(item_soup_first, item_record));
    AlbedoRecords.Store(record * 4, item_albedo);
  }
  // Build 3 (5d): a character's, one a geometry from its InstanceID on, from the table the CPU wrote after the items.
  if (i == 0 && ok)
    for (uint k = 0; k < c.w && k < kMaxCharacterRecords; ++k) {
      const uint3 entry = Items.Load3(c.z + kCharacterRecordBytes * k);
      Records.Store2((record + k) * 8, entry.xy);
      AlbedoRecords.Store((record + k) * 4, entry.z);
    }
}

[numthreads(64, 1, 1)] void StageBones(uint3 thread : SV_DispatchThreadID) {
  uint rows;
  BoneMatrices.GetDimensions(rows);
  const uint t = thread.x;
  if (t == 0) {
    StageOut.Store2(stage_offset, uint2(stage_stamp, rows));
    StageOut.Store4(stage_offset + kSlotTranslation, asuint(float4(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, 0)));
    const bool none = (stage_flags & kNoPrimitive) != 0;
    [unroll] for (uint r = 0; r < 4; ++r)
      StageOut.Store4(stage_offset + kSlotLocalToWorld + 16 * r,
                      none ? uint4(kNaN, kNaN, kNaN, kNaN) : asuint(LocalToWorld[r]));
  }
  if (t < min(rows, stage_rows)) StageOut.Store4(stage_offset + kSlotBones + 16 * t, asuint(BoneMatrices[t]));
}

[numthreads(64, 1, 1)] void StageScene(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x;
  if (i == 0) {
    StageOut.Store2(stage_offset, uint2(stage_stamp, instance_count));
    StageOut.Store4(stage_offset + kSlotTranslation, asuint(float4(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, 0)));
  }
  if (i >= instance_count) return;
  uint scene_rows, stride;
  Scene.GetDimensions(scene_rows, stride);
  const uint at = i * id_stride;
  const uint id = skin_bytes >= 4 && at <= skin_bytes - 4 ? SkinData.Load(at) : 0xFFFFFFFFu;
  const uint to = stage_offset + kSlotPropRows + 64 * i;
  if (id < scene_rows / 28) {
    [unroll] for (uint r = 0; r < 4; ++r) StageOut.Store4(to + 16 * r, asuint(Scene[28 * id + r]));
  } else {
    [unroll] for (uint r = 0; r < 4; ++r) StageOut.Store4(to + 16 * r, uint4(kNaN, kNaN, kNaN, kNaN));
  }
}

[numthreads(64, 1, 1)] void CopyMask(uint3 thread : SV_DispatchThreadID) {
  const uint word = thread.x;
  if (word >= kMaskGrid * kMaskGrid / 32) return;
  uint width, height, mips;
  MaskTexture.GetDimensions(0, width, height, mips);
  const float lod = max(log2(float(max(max(width, height), 1u)) / kMaskGrid), 0.0);
  const uint y = word / (kMaskGrid / 32), x0 = word % (kMaskGrid / 32) * 32;
  uint bits = 0;
  for (uint k = 0; k < 32; ++k) {
    const float2 uv = (float2(x0 + k, y) + 0.5) / kMaskGrid;
    if (MaskTexture.SampleLevel(MaskSampler, uv, lod).x >= 0.5) bits |= 1u << k;
  }
  Masks.Store(mask_slot * kMaskSlotBytes + word * 4, bits);
}
