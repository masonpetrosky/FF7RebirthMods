// The opaque LocalVF prepass. One indirect dispatch per section, one group per visible
// meshlet. Its argument buffer stays INDIRECT_ARGUMENT. The game's culling list and the
// primitive IDs are valid only in this command list. See docs/recon.md, "LocalVF meshlets".
// SPDX-License-Identifier: MIT
#include "gpu/view_layout.h"
#include "geometry/meshlet_layout.h"

StructuredBuffer<float4> Scene : register(t0);
StructuredBuffer<uint4> Meshlets : register(t1);
StructuredBuffer<uint> Vertices : register(t2);
StructuredBuffer<uint> Triangles : register(t3);
Buffer<float> Positions : register(t4);
Buffer<uint2> Visible : register(t5);
Buffer<int> PrimitiveIds : register(t6);

cbuffer Globals : register(b0) {
  uint4 unused;
  uint visible_offset;
  uint primitive_offset;
};
cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b2) {
  uint slot;
  uint stamp;
  uint capacity;
};
RWByteAddressBuffer Out : register(u0);
RWByteAddressBuffer Flat : register(u1);  // build input, released when this list finishes

[numthreads(64, 1, 1)] void Clear(uint i : SV_DispatchThreadID) {
  if (i == 0) {
    // One prop, identity placement. Vertices are already in translated world space.
    Out.Store4(slot, uint4(stamp, 1, 0, capacity));
    Out.Store4(slot + 16, 0);
    Out.Store4(slot + 32, asuint(float4(1, 0, 0, 0)));
    Out.Store4(slot + 48, asuint(float4(0, 1, 0, 0)));
    Out.Store4(slot + 64, asuint(float4(0, 0, 1, 0)));
    Out.Store4(slot + 80, asuint(float4(0, 0, 0, 1)));
  }
  // DXR inactive triangles beyond the end of this list and for any failed read.
  if (i < capacity) {
    const uint3 invalid = uint3(0x7fc00000u, 0, 0);
    const uint at = i * 36;
    Flat.Store3(at, invalid);
    Flat.Store3(at + 12, invalid);
    Flat.Store3(at + 24, invalid);
  }
}

groupshared uint4 mesh;
groupshared float3 axes[4];
groupshared uint first;

void BeginMesh(uint group) {
  mesh = 0;
  uint n, stride;
  Visible.GetDimensions(n);
  if (visible_offset >= n || group >= n - visible_offset) return;
  const uint2 item = Visible[visible_offset + group];
  const uint index = item.y & 0xfffffu;
  Meshlets.GetDimensions(n, stride);
  if (index >= n) return;
  const uint4 m = Meshlets[index];
  if (m.x == 0 || m.x > 128 || m.z == 0 || m.z > FF7RT_MESH_MAX_TRIS) return;
  Vertices.GetDimensions(n, stride);
  if (m.y >= n || m.x > n - m.y) return;
  Triangles.GetDimensions(n, stride);
  if (m.w >= n || m.z > n - m.w) return;
  PrimitiveIds.GetDimensions(n);
  if (primitive_offset >= n || item.x >= n - primitive_offset) return;
  const uint primitive = asuint(PrimitiveIds[primitive_offset + item.x]);
  Scene.GetDimensions(n, stride);
  if (primitive >= n / 28) return;
  [unroll] for (uint r = 0; r < 4; ++r) axes[r] = Scene[28 * primitive + r].xyz;
  axes[3] += ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  mesh = m;
}

struct Face {
  float3 p[3];
};
bool ReadFace(uint t, out Face face) {
  face = (Face)0;
  const uint tri = Triangles[mesh.w + t];
  const uint3 corners = (tri >> uint3(0, 10, 20)) & 1023u;
  if (any(corners >= mesh.x)) return false;
  uint n;
  Positions.GetDimensions(n);
  [unroll] for (uint k = 0; k < 3; ++k) {
    const uint vertex = Vertices[mesh.y + corners[k]];
    if (vertex >= n / 3) return false;
    const uint v = vertex * 3;
    face.p[k] = float3(Positions[v], Positions[v + 1], Positions[v + 2]);
    if (!all(abs(face.p[k]) <= 1e8)) return false;
  }
  return true;
}

[numthreads(64, 1, 1)] void Decode(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  if (group.y != 0 || group.z != 0) return;
  if (lane == 0) {
    BeginMesh(group.x);
    if (mesh.z) {
      uint base;
      Out.InterlockedAdd(slot + 8, mesh.z, base);
      if (base >= capacity || mesh.z > capacity - base) mesh.z = 0;
      first = base;
    }
  }
  GroupMemoryBarrierWithGroupSync();
  for (uint t = lane; t < mesh.z; t += 64) {
    Face face;
    if (!ReadFace(t, face)) continue;
    const uint dest = 36 * (first + t);
    [unroll] for (uint j = 0; j < 3; ++j) {
      const float3 p = face.p[j];
      Flat.Store3(dest + 12 * j, asuint(p.x * axes[0] + p.y * axes[1] + p.z * axes[2] + axes[3]));
    }
  }
}

// Live path. The first list submitted for a view starts with a fresh set of requests
// and placements. Later lists share these counters in the same ordered direct queue.
// Out is the view's private allocation in work_, Flat in Gather is the TLAS instance range.
ByteAddressBuffer Addresses : register(t7);
ByteAddressBuffer FirstList : register(t8);
static const uint kThreads = 16 * 128;
[numthreads(128, 1, 1)] void Start(uint i : SV_DispatchThreadID) {
  if (FirstList.Load(0) == 0) return;
  for (uint j = i; j < FF7RT_MESH_KEYS / 16; j += kThreads) Out.Store4(j * 16, 0);
  for (uint j = i; j < FF7RT_MESH_CACHE; j += kThreads)
    Out.Store4(FF7RT_MESH_LOOKUP + 16 * j, Addresses.Load4(16 * j));
  for (uint j = i; j < (FF7RT_MESH_INST - FF7RT_MESH_PENDING) / 16; j += kThreads)
    Out.Store4(FF7RT_MESH_PENDING + 16 * j, 0);
}

// Counts in the first words of the report. The BLAS table is read-only within a view.
static const uint kPlaced = 0, kRequests = 4, kTriangles = 8, kMiss = 12, kCopy = 16, kInvalid = 20;
void Count(uint counter, uint value) {
  uint unused_value;
  Out.InterlockedAdd(counter, value, unused_value);
}

uint Mix(uint h) {
  h ^= h >> 16;
  h *= 0x7feb352du;
  h ^= h >> 15;
  h *= 0x846ca68bu;
  return h ^ (h >> 16);
}

// Claim a pair of nonzero words. A matching first word competes for the second,
// and a mismatch proceeds to the next slot. No inter-group wait. A full table
// may issue a duplicate, which is safer than dropping a unique placement.
bool Claim(uint at, uint size, uint2 key) {
  [loop] for (uint j = 0; j < FF7RT_MESH_PROBES; ++j) {
    const uint p = at + 8 * ((key.x + j) & (size - 1));
    uint prev;
    Out.InterlockedCompareExchange(p, 0, key.x, prev);
    if (prev != 0 && prev != key.x) continue;
    Out.InterlockedCompareExchange(p + 4, 0, key.y, prev);
    if (prev == key.y) return false;
    if (prev == 0) return true;
  }
  return true;
}

uint2 Lookup(uint2 key) {
  [loop] for (uint j = 0; j < FF7RT_MESH_PROBES; ++j) {
    const uint pos = (key.x + j) & (FF7RT_MESH_CACHE - 1);
    const uint4 e = Out.Load4(FF7RT_MESH_LOOKUP + pos * 16);
    if (all(e.xy == key)) {
      uint ignored;
      Out.InterlockedOr(FF7RT_MESH_USED + (pos >> 5) * 4, 1u << (pos & 31), ignored);
      return e.zw;
    }
  }
  return 0;
}

void Append(uint2 key, uint2 address) {
  uint2 placement = key;
  [unroll] for (uint r = 0; r < 4; ++r) {
    const uint3 v = asuint(axes[r]);
    placement = uint2(Mix(placement.x ^ v.x ^ (v.y * 31u) ^ (v.z * 997u)),
                      Mix(placement.y + v.z + (v.y * 397u) + (v.x * 13u)));
  }
  if (!Claim(FF7RT_MESH_PLACED, 2 * FF7RT_MESH_INSTANCES, max(1u, placement))) {
    Count(kCopy, 1);
    return;
  }
  uint index;
  Out.InterlockedAdd(kPlaced, 1, index);
  if (index >= FF7RT_MESH_INSTANCES) return;
  const uint at = FF7RT_MESH_INST + index * 64;
  [unroll] for (uint r = 0; r < 3; ++r)
    Out.Store4(at + r * 16, asuint(float4(axes[0][r], axes[1][r], axes[2][r], axes[3][r])));
  // A moving opaque prop. No UV record. Its transform can be mirrored and DXR
  // applies the front-face convention in object space, so match the raster winding.
  // Rays meet it from both sides (draw_geometry.hlsl, kBothSides).
  // Its mask: all bits but kStatic, kBodies and kOneSided (draws.hpp).
  const uint idMask = (0x75u << 24) | 0x900000u | index;
  Out.Store4(at + 48, uint4(idMask, (3u << 24) | (mesh.z << 1), address));
}

groupshared uint sum_keys, xor_keys, invalid;
groupshared float3 vertices[3 * FF7RT_MESH_MAX_TRIS];

// Read every position and triangle. Streaming can replace storage at the *same*
// descriptor, address and mesh index. The order-sensitive fingerprint belongs to
// the resulting object-space triangle data only. Transform and LOD remain live.
[numthreads(64, 1, 1)] void Place(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  if (group.y != 0 || group.z != 0) return;
  if (lane == 0) {
    first = 0xffffffffu;
    BeginMesh(group.x);
    sum_keys = mesh.z;
    xor_keys = mesh.z;
    invalid = 0;
    if (mesh.z) {
      Count(kTriangles, mesh.z);
      bool rigid = all(abs(axes[3]) <= 1e8);
      [unroll] for (uint r = 0; r < 3; ++r) {
        const float scale = length(axes[r]);
        rigid = rigid && scale >= 1e-3 && scale <= 1e3;
      }
      invalid = !rigid || !(abs(dot(cross(axes[0], axes[1]), axes[2])) > 1e-12);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  uint h = 0, g = 0;
  for (uint t = lane; t < mesh.z; t += 64) {
    Face face;
    if (!ReadFace(t, face)) {
      InterlockedOr(invalid, 1);
      continue;
    }
    uint a = t + 1, b = (t + 1) * 0x9e3779b9u;
    [unroll] for (uint j = 0; j < 3; ++j) {
      vertices[3 * t + j] = face.p[j];
      const uint3 v = asuint(face.p[j]);
      [unroll] for (uint k = 0; k < 3; ++k) {
        a = (a ^ v[k]) * 16777619u;
        b = (b + v[k]) * 0x85ebca6bu;
        b = (b << 13) | (b >> 19);
      }
    }
    h += Mix(a);
    g ^= Mix(b);
  }
  h = WaveActiveSum(h);
  g = WaveActiveBitXor(g);
  if (WaveIsFirstLane()) {
    InterlockedAdd(sum_keys, h);
    InterlockedXor(xor_keys, g);
  }
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0 && mesh.z) {
    if (invalid) {
      Count(kInvalid, 1);
    } else {
      const uint2 key = max(1u, uint2(Mix(sum_keys), Mix(xor_keys)));
      const uint2 address = Lookup(key);
      if (any(address)) {
        Append(key, address);
      } else {
        Count(kMiss, 1);
        if (Claim(FF7RT_MESH_PENDING, 4 * FF7RT_MESH_REQUESTS, key)) {
          uint i;
          Out.InterlockedAdd(kRequests, 1, i);
          if (i < FF7RT_MESH_REQUESTS) {
            Out.Store4(FF7RT_MESH_KEYS + 16 * i, uint4(key, mesh.z, 0));
            first = i;
          }
        }
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (first < FF7RT_MESH_REQUESTS) {
    const uint at = FF7RT_MESH_VERT + first * (FF7RT_MESH_MAX_TRIS * 36);
    for (uint v = lane; v < mesh.z * 3; v += 64) Out.Store3(at + v * 12, asuint(vertices[v]));
  }
}

[numthreads(64, 1, 1)] void Gather(uint i : SV_DispatchThreadID) {
  if (i >= capacity) return;
  const bool active = i < Out.Load(kPlaced);
  [unroll] for (uint r = 0; r < 4; ++r) {
    const uint at = i * 64 + r * 16;
    uint4 data = 0;
    if (active) data = Out.Load4(FF7RT_MESH_INST + at);
    Flat.Store4(at, data);
  }
}
