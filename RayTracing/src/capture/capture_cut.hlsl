// Environment capture, the cut: for every mesh of one rendering group, the meshlets of its finest streamed-in LOD
// (docs/plan.md, stage 1 environment capture design; docs/recon.md "The environment's LODs"). Reads our raw copies of
// the group's culling data. One thread per mesh:
//   root  = (MeshInfo +12) >> 16, mip = min(CurrentMeshMipIndices[mesh], mip count - 1) (MeshInfo +20),
//   limit = MeshInfo +48 + 4 mip;
//   walk the 8-wide hierarchy (416-byte nodes) from the root: a child (reference at +384 + 4 c) is visited when
//   limit < its error (+256 + 16 c, .w); a reference with the top bit set is a LOD group (64 bytes: first entry,
//   count) whose meshlets (MeshletGroupIndices) are taken when their own error (CullData +32) is at most the limit.
// A mesh of a prefab without the LOD hierarchy (PrimitiveInfo +12 bit 1 clear, the prefab's meshes +0 to +4) is flat:
// the game's culling pass sends its whole run of meshlets, MeshInfo +4 the first and +8 the count, straight to the
// meshlet pass (nodes without bit 30: the entry is the meshlet, no MeshletGroupIndices), whose LOD test passes them
// all (their CullData error is -1), and no LOD pass ever sees it (session 31, the cruise ship's capture 7739:
// whole groups of such prefabs; docs/recon.md). Its run is stored with root kFlatRoot and limit 0. A mesh in no
// prefab (or without the prefabs given) is cut through the hierarchy.
// The thread counts first, takes its output range with one atomic add, then walks again to write (mesh, meshlet)
// pairs, the decode's work list (capture_decode.hlsl). Every read is bounded by the copy's sizes (Constants), and a
// walk visits at most node_count nodes (a tree visits each once; a cycle in a torn copy must not hang the GPU);
// anything out of range is counted, never followed.
// SPDX-License-Identifier: MIT

ByteAddressBuffer MeshInfos : register(t0);
ByteAddressBuffer CurrentMips : register(t1);
ByteAddressBuffer Nodes : register(t2);
ByteAddressBuffer LodGroups : register(t3);
ByteAddressBuffer GroupIndices : register(t4);
ByteAddressBuffer CullData : register(t5);
ByteAddressBuffer PrimitiveInfos : register(t6);  // 144 bytes per prefab: +0 first mesh, +4 last mesh, +12 flags

// Per mesh 16 bytes: meshlet count, first output entry, root node, limit (float bits).
RWByteAddressBuffer MeshOut : register(u0);
// The selected meshlets, uint2 (mesh, meshlet) each, each mesh's run contiguous.
RWByteAddressBuffer MeshletOut : register(u1);
// 0 entries taken, 4 meshes that did not fit, 8 meshes with an out-of-range reference, 12 deepest stack, 16 the
// marker (written by ClearCounters, so a readback can tell the counters arrived).
RWByteAddressBuffer Counters : register(u2);

cbuffer Constants : register(b0) {
  uint mesh_count;
  uint mip_count;       // entries in CurrentMips
  uint node_count;
  uint lod_group_count;
  uint index_count;     // entries in GroupIndices
  uint meshlet_count;   // entries in CullData
  uint capacity;        // entries in MeshletOut
  uint marker;
  uint prefab_count;    // entries in PrimitiveInfos
  uint detail_mesh;     // source for three optional grass runs, or ~0
};

static const uint kStack = 64;
static const uint kFlatRoot = 0xFFFFFFFFu;
static const uint kLodHierarchy = 2;  // PrimitiveInfo +12

// Whether the mesh belongs to a prefab without the LOD hierarchy (the first prefab whose range holds it).
bool Flat(uint mesh) {
  for (uint p = 0; p < prefab_count; ++p) {
    const int2 range = asint(PrimitiveInfos.Load2(p * 144));
    if (range.x >= 0 && uint(range.x) <= mesh && int(mesh) <= range.y)
      return (PrimitiveInfos.Load(p * 144 + 12) & kLodHierarchy) == 0;
  }
  return false;
}

uint Walk(uint mesh, uint root, float limit, bool write, uint base, inout bool bad, inout uint deepest) {
  uint stack[kStack];
  uint top = 0;
  stack[top++] = root;
  uint n = 0, visits = 0;
  while (top > 0) {
    const uint node = stack[--top];
    if (node >= node_count) {
      bad = true;
      continue;
    }
    if (++visits > node_count) {
      bad = true;  // more visits than nodes: not a tree
      break;
    }
    for (uint c = 0; c < 8; ++c) {
      const int ref = asint(Nodes.Load(node * 416 + 384 + 4 * c));
      const float error = asfloat(Nodes.Load(node * 416 + 256 + 16 * c + 12));
      if (ref == -1 || !(limit < error)) continue;
      if (ref < 0) {
        const uint group = uint(ref) & 0x7FFFFFFFu;
        if (group >= lod_group_count) {
          bad = true;
          continue;
        }
        const uint first = LodGroups.Load(group * 64), count = LodGroups.Load(group * 64 + 4);
        if (first > index_count || count > index_count - first) {
          bad = true;
          continue;
        }
        for (uint e = first; e < first + count; ++e) {
          const uint m = GroupIndices.Load(e * 4);
          if (m >= meshlet_count) {
            bad = true;
            continue;
          }
          if (asfloat(CullData.Load(m * 68 + 32)) <= limit) {
            if (write) MeshletOut.Store2((base + n) * 8, uint2(mesh, m));
            ++n;
          }
        }
      } else if (top < kStack) {
        stack[top++] = uint(ref);
        deepest = max(deepest, top);
      } else {
        bad = true;
      }
    }
  }
  return n;
}

[numthreads(1, 1, 1)] void ClearCounters() {
  Counters.Store4(0, uint4(0, 0, 0, 0));
  Counters.Store(16, marker);
}

[numthreads(64, 1, 1)] void Cut(uint3 thread : SV_DispatchThreadID) {
  const uint mesh = thread.x;
  const bool extra = mesh >= mesh_count;
  if (extra && (detail_mesh >= mesh_count || mesh - mesh_count >= 3)) return;
  const uint source = extra ? detail_mesh : mesh;
  const uint record = source * 112;
  uint unused_value;
  if (!extra && Flat(source)) {
    const uint first = MeshInfos.Load(record + 4), count = MeshInfos.Load(record + 8);
    uint n = count, base = 0;
    if (first > meshlet_count || count > meshlet_count - first) {
      Counters.InterlockedAdd(8, 1, unused_value);  // a run past the copied meshlets: counted, not followed
      n = 0;
    }
    Counters.InterlockedAdd(0, n, base);
    if (base > capacity || n > capacity - base) {
      Counters.InterlockedAdd(4, 1, unused_value);
      n = 0;
    }
    for (uint i = 0; i < n; ++i) MeshletOut.Store2((base + i) * 8, uint2(mesh, first + i));
    MeshOut.Store4(mesh * 16, uint4(n, base, kFlatRoot, 0));
    return;
  }
  const uint root = MeshInfos.Load(record + 12) >> 16;
  const int mips = asint(MeshInfos.Load(record + 20));
  const uint current = source < mip_count ? CurrentMips.Load(source * 4) : 0;
  const uint mip = extra ? mesh - mesh_count + 1 : min(current, uint(max(mips - 1, 0)));
  const float limit = asfloat(MeshInfos.Load(record + 48 + 4 * min(mip, 15u)));
  if (extra) {
    // Event 4260, Gongaga. An empty extra run falls back to the regular cut. Never walk above residency.
    MeshOut.Store4(mesh * 16, uint4(0, 0, root, asuint(limit)));
    if (source >= mip_count || current >= mip || mips != 4 || MeshInfos.Load(record) != 5 ||
        MeshInfos.Load(record + 8) != 40 || !(limit > 0) || Flat(source)) return;
  }
  bool bad = false;
  uint deepest = 0;
  uint n = Walk(mesh, root, limit, false, 0, bad, deepest);
  if (extra && (bad || n != (mip == 1 ? 12u : mip == 2 ? 6u : 5u))) return;
  uint base = 0;
  Counters.InterlockedAdd(0, n, base);
  if (base > capacity || n > capacity - base) {
    Counters.InterlockedAdd(4, 1, unused_value);
    n = 0;
  } else if (n > 0) {
    Walk(mesh, root, limit, true, base, bad, deepest);
  }
  MeshOut.Store4(mesh * 16, uint4(n, base, root, asuint(limit)));
  if (bad) Counters.InterlockedAdd(8, 1, unused_value);
  Counters.InterlockedMax(12, deepest, unused_value);
}
