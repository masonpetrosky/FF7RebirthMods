// Environment capture, the cut: for every mesh of one rendering group, the meshlets of its finest streamed-in LOD
// (docs/plan.md, stage 1 environment capture design; docs/recon.md "The environment's LODs"). Reads our raw copies of
// the group's culling data. One thread per mesh:
//   root  = (MeshInfo +12) >> 16, mip = min(CurrentMeshMipIndices[mesh], mip count - 1) (MeshInfo +20),
//   limit = MeshInfo +48 + 4 mip;
//   walk the 8-wide hierarchy (416-byte nodes) from the root: a child (reference at +384 + 4 c) is visited when
//   limit < its error (+256 + 16 c, .w); a reference with the top bit set is a LOD group (64 bytes: first entry,
//   count) whose meshlets (MeshletGroupIndices) are taken when their own error (CullData +32) is at most the limit.
// The thread counts first, takes its output range with one atomic add, then walks again to write. Every read is
// bounded by the copy's sizes (Constants); anything out of range is counted, never followed.
// SPDX-License-Identifier: MIT

ByteAddressBuffer MeshInfos : register(t0);
ByteAddressBuffer CurrentMips : register(t1);
ByteAddressBuffer Nodes : register(t2);
ByteAddressBuffer LodGroups : register(t3);
ByteAddressBuffer GroupIndices : register(t4);
ByteAddressBuffer CullData : register(t5);

// Per mesh 16 bytes: meshlet count, first output entry, root node, limit (float bits).
RWByteAddressBuffer MeshOut : register(u0);
// The selected meshlets (uint each), each mesh's run contiguous.
RWByteAddressBuffer MeshletOut : register(u1);
// 0 entries taken, 4 meshes that did not fit, 8 meshes with an out-of-range reference, 12 deepest stack.
RWByteAddressBuffer Counters : register(u2);

cbuffer Constants : register(b0) {
  uint mesh_count;
  uint mip_count;       // entries in CurrentMips
  uint node_count;
  uint lod_group_count;
  uint index_count;     // entries in GroupIndices
  uint meshlet_count;   // entries in CullData
  uint capacity;        // entries in MeshletOut
  uint unused;
};

static const uint kStack = 64;

uint Walk(uint root, float limit, bool write, uint base, inout bool bad, inout uint deepest) {
  uint stack[kStack];
  uint top = 0;
  stack[top++] = root;
  uint n = 0;
  while (top > 0) {
    const uint node = stack[--top];
    if (node >= node_count) {
      bad = true;
      continue;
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
        for (uint e = first; e < first + count; ++e) {
          if (e >= index_count) {
            bad = true;
            break;
          }
          const uint m = GroupIndices.Load(e * 4);
          if (m >= meshlet_count) {
            bad = true;
            continue;
          }
          if (asfloat(CullData.Load(m * 68 + 32)) <= limit) {
            if (write) MeshletOut.Store((base + n) * 4, m);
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

[numthreads(1, 1, 1)] void ClearCounters() { Counters.Store4(0, uint4(0, 0, 0, 0)); }

[numthreads(64, 1, 1)] void Cut(uint3 thread : SV_DispatchThreadID) {
  const uint mesh = thread.x;
  if (mesh >= mesh_count) return;
  const uint record = mesh * 112;
  const uint root = MeshInfos.Load(record + 12) >> 16;
  const int mips = asint(MeshInfos.Load(record + 20));
  const uint current = mesh < mip_count ? CurrentMips.Load(mesh * 4) : 0;
  const uint mip = min(current, uint(max(mips - 1, 0)));
  const float limit = asfloat(MeshInfos.Load(record + 48 + 4 * min(mip, 15u)));
  bool bad = false;
  uint deepest = 0;
  uint n = Walk(root, limit, false, 0, bad, deepest);
  uint base = 0;
  Counters.InterlockedAdd(0, n, base);
  uint unused_value;
  if (base + n > capacity) {
    Counters.InterlockedAdd(4, 1, unused_value);
    n = 0;
  } else if (n > 0) {
    Walk(root, limit, true, base, bad, deepest);
  }
  MeshOut.Store4(mesh * 16, uint4(n, base, root, asuint(limit)));
  if (bad) Counters.InterlockedAdd(8, 1, unused_value);
  Counters.InterlockedMax(12, deepest, unused_value);
}
