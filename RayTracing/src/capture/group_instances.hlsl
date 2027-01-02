// A scene's instances of the environment (docs/plan.md, stage 1): a D3D12_RAYTRACING_INSTANCE_DESC per control point of
// our copies of the game's groups, its BLAS that of the point's prefab (control point +0 & 0x3FFFFFFF), its transform
// the game's own (as tests/accel_instances.hlsl, checked in tests/rt_test.cpp):
//   translated world = rotate(q, p) + (PreViewTranslation + ((control point + group origin) + MassiveEnvironmentOrigin))
// with MassiveEnvironmentOrigin from the base pass's $Globals and PreViewTranslation from the scene's View. The
// instance's ID is its prefab's first mesh record (alpha.hlsli), and an instance whose prefab has no mesh with a mask
// that can drop a texel is forced opaque (its BLAS geometries are all built non-opaque: masks may come after the BLAS).
//
// The game's groups hold far more points than it draws: hundreds of thousands of plants and stones of a metre, over
// kilometres. Placed one and all they took a millisecond to build a TLAS of, and where they filled its room whole
// groups had none, buildings among them (docs/recon.md, "What the instance table holds"). So a scene holds the points
// the game's own culling pass would keep, by their size in this view, whatever way they lie from the camera, and
// where even those have no room the largest of them. All of it is decided here, in the frame that is traced: the first
// frame of a shot is as right as the next, and the instances stand in the same order from frame to frame.
//   Count:  each block of 64 points: to which step each is kept (group_instances.h).
//   Decide: one group: the first step whose points all have room, and every block's first instance.
//   Place:  the blocks' points that are kept, written as instances.
//   Rest:   the room left over, inactive (a scene's characters and props stand behind it).
//
// Build 3 (7b), after session 20's slivers: the rotation is made from the quaternion as it is, so a control point that
// is not a rigid placement (a quaternion not of unit length, a position not finite or past kMaxPosition: a copy caught
// as its group streams) would be a scaled and sheared instance; it places nothing instead, and its group counts it.
// SPDX-License-Identifier: MIT

#include "capture/group_instances.h"
#include "gpu/view_layout.h"

ByteAddressBuffer Copies : register(t0);     // our copies of the game's arrays: control points of 32 bytes
ByteAddressBuffer Table : register(t1);      // the scene's groups and their prefabs (group_instances.h)
ByteAddressBuffer Records : register(t2);    // uint2 per mesh (mesh_records.hlsl)
RWByteAddressBuffer Descs : register(u0);    // 64 bytes per instance
RWByteAddressBuffer Results : register(u1);  // at results_at what comes back (group_instances.h), zeroed before
RWByteAddressBuffer Blocks : register(u2);   // at blocks_at FF7RT_BLOCK_BYTES a block, between these passes alone

cbuffer Globals : register(b0) {  // the game's $Globals at the base pass, or our copy of its first member
  float4 MassiveEnvironmentOrigin;
};
cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b2) {
  uint groups;          // the scene's groups
  uint blocks;          // and their blocks
  uint first_instance;  // the scene's first instance in Descs
  uint room;            // how many instances its environment may take
  uint records_count;   // Records' size in records
  uint results_at;
  uint blocks_at;
#ifdef WIND_PLACE
  uint wind_group;
  uint wind_placements;
  uint tree_group;
  uint tree_placements;
#endif
};

static const uint kForceOpaque = 0x4;  // D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE
// D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE: the game's meshes wind their front faces counter-
// clockwise, DXR's default clockwise (on Kalm the default called none of the faces the camera sees a front,
// tests/probes_test.cpp); the probes tell inside from outside by the faces their rays meet (probes.hlsl, Trace).
static const uint kFrontCounterClockwise = 0x2;
// D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE: every ray meets the level's faces from behind too: one that
// does started inside something, and finds no light (scene_rays.hlsli, kAsDrawn).
static const uint kBothSides = 0x1;
static const uint kMask = 0x73;        // all bits except kDynamic, kBodies and kOneSided (draws.hpp)
static const uint kMostMeshes = 256;   // a prefab with more is never forced opaque
static const float kMaxPosition = 1e8;  // cm: 1,000 km

struct Group {
  uint index, first_block, points, points_at, first_prefab, prefabs;
  float3 origin;
};

// The group a block is of: the last whose first block is not past it.
Group GroupOf(uint block) {
  uint low = 0, high = groups;
  while (high - low > 1) {
    const uint middle = (low + high) / 2;
    if (Table.Load(middle * FF7RT_GROUP_BYTES) <= block) low = middle;
    else high = middle;
  }
  const uint4 a = Table.Load4(low * FF7RT_GROUP_BYTES), b = Table.Load4(low * FF7RT_GROUP_BYTES + 16);
  Group g;
  g.index = low;
  g.first_block = a.x;
  g.points = a.y;
  g.points_at = a.z;
  g.first_prefab = a.w;
  g.prefabs = b.x;
  g.origin = asfloat(b.yzw);
  return g;
}

struct Placement {
  float4 q;
  float3 t;       // translated world
  uint prefab_at;  // its prefab's entry in Table
  uint4 prefab;    // the entry's first half: the BLAS, the first mesh record, the meshes
  bool rigid;
};

// A control point's placement; false where its prefab has no BLAS.
bool PlacementOf(Group g, uint i, out Placement p) {
  p = (Placement)0;
  const uint4 head = Copies.Load4(g.points_at + i * 32);
  const uint prefab = head.x & 0x3FFFFFFFu;
  if (prefab >= g.prefabs) return false;
  p.prefab_at = FF7RT_PREFABS_AT + (g.first_prefab + prefab) * FF7RT_PREFAB_BYTES;
  p.prefab = Table.Load4(p.prefab_at);
  if ((p.prefab.x | p.prefab.y) == 0) return false;
  const float3 position = asfloat(head.yzw);
  p.q = asfloat(Copies.Load4(g.points_at + i * 32 + 16));
  precise const float3 t =
      ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz + ((position + g.origin) + MassiveEnvironmentOrigin.xyz);
  p.t = t;
  const float qq = dot(p.q, p.q);  // (NaN fails every comparison)
  p.rigid = qq >= 0.9 && qq <= 1.1 && all(abs(position) <= kMaxPosition) && all(abs(t) <= kMaxPosition);
  return true;
}

uint BlockAt(uint block) { return blocks_at + block * FF7RT_BLOCK_BYTES; }

#if COUNT
groupshared uint g_counts[4];      // how many of the block's points end at each step, a byte each
groupshared uint g_last_steps[8];  // each point's last step, four bits each

// The last step a control point is kept at: 0 none.
uint LastStep(Group g, uint i) {
  Placement p;
  if (!PlacementOf(g, i, p)) return 0;
  if (!p.rigid) {
    uint previous;
    Results.InterlockedAdd(results_at + FF7RT_ENVIRONMENT_HEADER + g.index * FF7RT_ENVIRONMENT_GROUP + 4, 1, previous);
    return 0;
  }
  const float4 sphere = asfloat(Table.Load4(p.prefab_at + 16));
  const float3 centre = p.t + sphere.xyz + 2 * cross(p.q.xyz, cross(p.q.xyz, sphere.xyz) + p.q.w * sphere.xyz);
  const float3 away = centre - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  // The projection's scale of x, squared: the first column of the view's rotation times it.
  const float3 scaled = float3(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP].x,
                               ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1].x,
                               ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2].x);
  const float times = sphere.w * dot(scaled, scaled) / max(dot(away, away), 1.0);  // the least size it is of
  if (!(times > 1)) return 0;
  return 1 + uint(min(2 * log2(times), float(FF7RT_STEPS - 2)));
}

[numthreads(FF7RT_BLOCK_POINTS, 1, 1)] void Count(uint3 thread_group : SV_GroupID, uint i : SV_GroupIndex) {
  if (i < 4) g_counts[i] = 0;
  if (i < 8) g_last_steps[i] = 0;
  GroupMemoryBarrierWithGroupSync();
  const uint block = thread_group.x;
  const Group g = GroupOf(block);
  const uint point_index = (block - g.first_block) * FF7RT_BLOCK_POINTS + i;
  const uint last = point_index < g.points ? LastStep(g, point_index) : 0;
  if (last != 0) {
    InterlockedAdd(g_counts[last >> 2], 1u << ((last & 3) * 8));
    InterlockedOr(g_last_steps[i >> 3], last << ((i & 7) * 4));
  }
  GroupMemoryBarrierWithGroupSync();
  if (i < 4) Blocks.Store(BlockAt(block) + i * 4, g_counts[i]);
  if (i < 8) Blocks.Store(BlockAt(block) + FF7RT_BLOCK_LAST_STEPS + i * 4, g_last_steps[i]);
}

#elif DECIDE
static const uint kThreads = 256;
groupshared uint g_kept[FF7RT_STEPS];  // at each step, the scene's points
groupshared uint g_run[kThreads];      // at the step taken, each thread's run of blocks

// How many of a block's points are kept at a step.
uint KeptAt(uint4 counts, uint step) {
  uint kept = 0;
  for (uint s = step; s < FF7RT_STEPS; ++s) kept += (counts[s >> 2] >> ((s & 3) * 8)) & 0xFFu;
  return kept;
}

[numthreads(kThreads, 1, 1)] void Decide(uint i : SV_GroupIndex) {
  if (i < FF7RT_STEPS) g_kept[i] = 0;
  GroupMemoryBarrierWithGroupSync();
  const uint run = (blocks + kThreads - 1) / kThreads, first = min(i * run, blocks), end = min(first + run, blocks);
  uint kept[FF7RT_STEPS];
  uint s, b;
  for (s = 0; s < FF7RT_STEPS; ++s) kept[s] = 0;
  for (b = first; b < end; ++b) {
    const uint4 counts = Blocks.Load4(BlockAt(b));
    for (s = 1; s < FF7RT_STEPS; ++s) kept[s] += (counts[s >> 2] >> ((s & 3) * 8)) & 0xFFu;
  }
  uint previous;
  for (s = FF7RT_STEPS - 1; s > 0; --s) {
    if (s + 1 < FF7RT_STEPS) kept[s] += kept[s + 1];
    InterlockedAdd(g_kept[s], kept[s], previous);
  }
  GroupMemoryBarrierWithGroupSync();
  uint step = 1;
  while (step < FF7RT_STEPS - 1 && g_kept[step] > room) ++step;
  g_run[i] = kept[step];
  GroupMemoryBarrierWithGroupSync();
  uint at = 0;
  for (uint r = 0; r < i; ++r) at += g_run[r];
  for (b = first; b < end; ++b) {
    Blocks.Store(BlockAt(b) + FF7RT_BLOCK_FIRST, at);
    at += KeptAt(Blocks.Load4(BlockAt(b)), step);
  }
  if (i == 0) Results.Store3(results_at, uint3(step, min(g_kept[step], room), g_kept[1]));
}

#elif PLACE
groupshared uint g_kept[2];  // the block's points that are kept, a bit each

// Gongaga, dispatches 3642/3675/3697. The projected error depends on the near side of the rotated
// mesh bound and the most oblique tangent, not simply on distance to the control point. Use the same
// per-view scale and per-mesh error limits. Leave the regular BLAS and its UV record paired on any miss.
void GrassDetail(Group g, inout Placement p) {
  const uint info = p.prefab.w & 0x7FFFFFFFu;
  p.prefab.w = 1;
  const float4 sphere = asfloat(Copies.Load4(info + 32));
  const float4 limits = asfloat(Copies.Load4(info + 48));
  if (!(sphere.w > 0 && limits.x == 0 && all(limits.yzw > limits.xyz))) return;
  const float3 rotated = sphere.xyz + 2 * cross(p.q.xyz, cross(p.q.xyz, sphere.xyz) + p.q.w * sphere.xyz);
  const float3 delta = p.t + rotated - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 forward = float3(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP].w,
                                ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1].w,
                                ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2].w);
  const float z = abs(dot(delta, forward)), r = sphere.w, d2 = dot(delta, delta);
  if (!(z > r && d2 > r * r)) return;
  const float tangent = z * sqrt(d2 - r * r) - r * sqrt(max(d2 - z * z, 0));
  const float bound = (z - r) * tangent / d2;
  const uint choices = FF7RT_PREFABS_AT + (g.first_prefab + g.prefabs) * FF7RT_PREFAB_BYTES;
  const float scale = asfloat(Table.Load(choices + 16));
  const float3 thresholds = limits.yzw * scale;
  const uint level = bound >= thresholds.z ? 3 : bound >= thresholds.y ? 2 : bound >= thresholds.x ? 1 : 0;
  if (level == 0) return;
  const uint4 choice = Table.Load4(choices + (level - 1) * FF7RT_PREFAB_BYTES);
  if (any(choice.xy) && choice.w == 1) p.prefab = choice;
}

// Whether no mesh of a prefab has a mask that can drop a texel (masked or transparent); records past the buffer: opaque.
bool Opaque(uint first_record, uint meshes) {
  if (meshes > kMostMeshes) return false;
  for (uint m = 0; m < meshes; ++m) {
    const uint r = first_record + m, record = r < records_count ? Records.Load(r * 8 + 4) : 0;
    if ((record >> 30) == 3 || record == 0x40000001u) return false;
  }
  return true;
}

[numthreads(FF7RT_BLOCK_POINTS, 1, 1)] void Place(uint3 thread_group : SV_GroupID, uint i : SV_GroupIndex) {
  const uint block = thread_group.x, at = BlockAt(block);
  if (i < 2) g_kept[i] = 0;
  GroupMemoryBarrierWithGroupSync();
  const uint step = Results.Load(results_at);
  const uint last = (Blocks.Load(at + FF7RT_BLOCK_LAST_STEPS + (i >> 3) * 4) >> ((i & 7) * 4)) & 15u;
  if (last >= step) InterlockedOr(g_kept[i >> 5], 1u << (i & 31));
  GroupMemoryBarrierWithGroupSync();
  const Group g = GroupOf(block);
  const uint first = Blocks.Load(at + FF7RT_BLOCK_FIRST);
  if (i == 0 && block == g.first_block)
    Results.Store(results_at + FF7RT_ENVIRONMENT_HEADER + g.index * FF7RT_ENVIRONMENT_GROUP, first);
  if (last < step) return;
  const uint before = countbits(g_kept[i >> 5] & ((1u << (i & 31)) - 1)) + (i >= 32 ? countbits(g_kept[0]) : 0);
  Placement p;
  if (first + before >= room || !PlacementOf(g, (block - g.first_block) * FF7RT_BLOCK_POINTS + i, p)) return;
  if (p.prefab.w & 0x80000000u) GrassDetail(g, p);
#ifdef WIND_PLACE
  // The pose pass wrote a replacement or zero for every point. Keep the
  // original visibility decision, instance order and static fallback.
  if (g.index == wind_group) {
    uint index = (block - g.first_block) * FF7RT_BLOCK_POINTS + i;
    uint4 replacement = 0;
    if (!(wind_placements & 0x80000000u))
      replacement = Results.Load4(wind_placements + index * 16);
    else if ((index >= 90943 && index < 100217) || (index >= 103298 && index < 106129))
      replacement = Results.Load4((wind_placements & 0x7fffffffu) + (index - 90943) * 16);
    if (any(replacement.xy)) p.prefab = replacement;
  }
  if (g.index == tree_group) {
    uint index = (block - g.first_block) * FF7RT_BLOCK_POINTS + i;
    if (index >= 507 && index <= 524) {
      uint4 tree = Results.Load4(tree_placements + (index - 507) * 16);
      if (any(tree.xy)) p.prefab = tree;
    }
  }
#endif
  const uint desc = (first_instance + first + before) * 64;
  const float4 q = p.q;
  const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
  const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
  const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
  Descs.Store4(desc, asuint(float4(1 - 2 * (yy + zz), 2 * (xy - wz), 2 * (xz + wy), p.t.x)));
  Descs.Store4(desc + 16, asuint(float4(2 * (xy + wz), 1 - 2 * (xx + zz), 2 * (yz - wx), p.t.y)));
  Descs.Store4(desc + 32, asuint(float4(2 * (xz - wy), 2 * (yz + wx), 1 - 2 * (xx + yy), p.t.z)));
  const uint flags = kFrontCounterClockwise | kBothSides | (Opaque(p.prefab.z, p.prefab.w) ? kForceOpaque : 0);
  Descs.Store4(desc + 48, uint4((p.prefab.z & 0xFFFFFFu) | (kMask << 24), flags << 24, p.prefab.xy));
}

#elif REST
// A thread group takes 1024 of the scene's places. An inactive instance has no BLAS, a mask of 0 and a transform of
// zeros, so that it is not in the TLAS's bounds either.
[numthreads(64, 1, 1)] void Rest(uint3 thread_group : SV_GroupID, uint i : SV_GroupIndex) {
  const uint used = Results.Load(results_at + 4);
  for (uint k = 0; k < 16; ++k) {
    const uint slot = thread_group.x * 1024 + k * 64 + i;
    if (slot < used || slot >= room) continue;
    [unroll] for (uint w = 0; w < 4; ++w) Descs.Store4((first_instance + slot) * 64 + w * 16, uint4(0, 0, 0, 0));
  }
}
#endif
