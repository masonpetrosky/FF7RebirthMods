// The CPU's own reading of a fake game's environment group, for the tests that build groups through the capture manager
// (tests/manager_test.cpp on Kalm's groups, tests/flat_group_test.cpp on the cruise ship's group without the LOD
// hierarchy): the group's arrays from the fake game's views (GroupData), its cut and decode as the Python tools make
// them (CpuCut, CpuDecode, CpuDecodeUv), and the manager's built generation checked against them (VerifyGroup).
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"

namespace ff7rt::test {

using Triangle = std::array<uint8_t, 36>;

inline uint64_t Fnv(const uint8_t* bytes, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
  for (size_t i = 0; i < n; ++i) {
    h ^= bytes[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

// tools/export_chain_reference.py's hash: FNV-1a over the triangles sorted as 36-byte strings.
inline uint64_t SortedHash(std::vector<Triangle> triangles) {
  std::sort(triangles.begin(), triangles.end());
  uint64_t h = 0xcbf29ce484222325ull;
  for (const Triangle& t : triangles) h = Fnv(t.data(), t.size(), h);
  return h;
}

// A triangle with its vertices' first UVs: 36 bytes of positions, then three half2 (the UV soup's 12 bytes).
using TriangleUv = std::array<uint8_t, 48>;

// A half's bits with every NaN made one quiet NaN: the decode reads the game's halves as floats and converts them
// back (f32tof16), which keeps every other value's bits.
inline void CanonicalHalves(TriangleUv* t) {
  for (size_t at = 36; at < 48; at += 2) {
    uint16_t h;
    memcpy(&h, t->data() + at, 2);
    if ((h & 0x7C00) == 0x7C00 && (h & 0x03FF) != 0) h = 0x7E00;
    memcpy(t->data() + at, &h, 2);
  }
}

inline uint64_t SortedHashUv(std::vector<TriangleUv> triangles) {
  for (TriangleUv& t : triangles) CanonicalHalves(&t);
  std::sort(triangles.begin(), triangles.end());
  uint64_t h = 0xcbf29ce484222325ull;
  for (const TriangleUv& t : triangles) h = Fnv(t.data(), t.size(), h);
  return h;
}

template <class T>
T LoadAt(const std::vector<uint8_t>& bytes, size_t at) {
  T v{};
  if (at + sizeof(T) <= bytes.size()) memcpy(&v, bytes.data() + at, sizeof(T));
  return v;
}

template <class T>
std::vector<T> As(const std::vector<uint8_t>& bytes) {
  std::vector<T> v(bytes.size() / sizeof(T));
  if (!v.empty()) memcpy(v.data(), bytes.data(), v.size() * sizeof(T));
  return v;
}

// A pass kind's array `array` (counted from its first array, the control points) of group element `element`, as the
// fake game holds it (empty when it has none).
inline std::vector<uint8_t> GroupArray(const FakeGame& game, PassKind kind, uint32_t array, uint32_t element) {
  const FakeView* v = game.View(kind, FirstArrayResource(kind) + array, element);
  if (v == nullptr) return {};
  const uint8_t* p = game.ViewBytes(*v);
  return std::vector<uint8_t>(p, p + size_t{v->count} * FakeElementSize(v->type));
}

// The element a pass kind's tables give the group with this fingerprint (the culling pass's `fallback` when that kind
// has no such group): Kalm's fake game has one numbering, the cruise ship's flat chain another per pass.
inline uint32_t ElementOf(const FakeGame& game, PassKind kind, uint64_t fingerprint, uint32_t fallback) {
  for (const auto& [e, x] : game.expected[static_cast<int>(kind)].elements)
    if (x.fingerprint == fingerprint) return e;
  return fallback;
}

// One group's arrays as the fake game holds them.
struct GroupData {
  uint32_t element = 0;                // the culling pass's
  uint32_t elements[kPassKinds] = {};  // per pass kind
  uint64_t fingerprint = 0;
  std::vector<uint8_t> mesh_infos, nodes, positions, texcoords;  // texcoords: R16G16_FLOAT, 4 bytes a vertex
  std::vector<int32_t> lod_groups;                               // 16 a group: first entry, count, ...
  std::vector<uint32_t> group_indices, meshlets, uvi, prims;
  std::vector<float> own_error;  // CullData +32 per meshlet
  std::vector<uint32_t> mips;    // as the fake game has them now
  std::vector<std::pair<uint32_t, uint32_t>> prefabs;
  // Per mesh: its prefab (the first whose range holds it) has no LOD hierarchy (PrimitiveInfo +12 bit 1 clear).
  std::vector<uint8_t> flat;
  bool lod_prefabs = false;  // any prefab has the hierarchy (else the group needs no LOD pass)
  uint32_t meshes() const { return static_cast<uint32_t>(mesh_infos.size() / 112); }
};

// `decode`: the pass whose arrays the decode reads (the base pass, or a shadow mesh pass for a group no base pass
// draws).
inline GroupData LoadGroup(const FakeGame& game, uint32_t element, uint64_t fingerprint,
                           PassKind decode = PassKind::kBase) {
  GroupData d;
  d.element = element;
  d.fingerprint = fingerprint;
  for (int k = 0; k < kPassKinds; ++k) d.elements[k] = ElementOf(game, static_cast<PassKind>(k), fingerprint, element);
  const auto array = [&](PassKind kind, uint32_t a) {
    return GroupArray(game, kind, a, d.elements[static_cast<int>(kind)]);
  };
  d.mesh_infos = array(PassKind::kCulling, 2);
  d.mips = As<uint32_t>(array(PassKind::kCulling, 3));
  const std::vector<uint8_t> primitives = array(PassKind::kCulling, 1);
  d.flat.assign(d.meshes(), 0);
  std::vector<uint8_t> decided(d.meshes(), 0);
  for (size_t p = 0; p + 144 <= primitives.size(); p += 144) {
    const int32_t first = LoadAt<int32_t>(primitives, p), last = LoadAt<int32_t>(primitives, p + 4);
    const bool lod = (LoadAt<uint32_t>(primitives, p + 12) & 2) != 0;
    d.lod_prefabs |= lod;
    d.prefabs.push_back(first >= 0 && first <= last
                            ? std::pair<uint32_t, uint32_t>{static_cast<uint32_t>(first), static_cast<uint32_t>(last)}
                            : std::pair<uint32_t, uint32_t>{1, 0});
    for (int64_t m = std::max(first, 0); m <= last && m < int64_t{d.meshes()}; ++m)
      if (!decided[static_cast<size_t>(m)]) {
        decided[static_cast<size_t>(m)] = 1;
        d.flat[static_cast<size_t>(m)] = !lod;
      }
  }
  d.lod_groups = As<int32_t>(array(PassKind::kLod, 1));
  d.nodes = array(PassKind::kLod, 2);
  const std::vector<uint8_t> cull = array(PassKind::kMeshlet, 1);
  for (size_t i = 0; i + 68 <= cull.size(); i += 68) d.own_error.push_back(LoadAt<float>(cull, i + 32));
  d.group_indices = As<uint32_t>(array(PassKind::kMeshlet, 2));
  d.meshlets = As<uint32_t>(array(decode, 1));
  d.uvi = As<uint32_t>(array(decode, 2));
  d.prims = As<uint32_t>(array(decode, 3));
  d.positions = array(decode, 4);
  d.texcoords = array(decode, 5);  // after the copied arrays: the decode's alone
  return d;
}

struct CpuMesh {
  uint32_t limit_bits = 0;
  std::vector<uint32_t> meshlets;  // sorted
  uint32_t triangles = 0;
  bool operator==(const CpuMesh&) const = default;
};

// tools/export_cut_reference.py: per mesh root = (MeshInfo +12) >> 16, mip = min(mips[m], mip count - 1) (+20), limit =
// MeshInfo +48 + 4 mip; walk the hierarchy from the root, visiting a child when limit < its error (+256 + 16 c, .w),
// and in a LOD group (reference with the top bit set) take the meshlets whose own error is at most the limit. A flat
// mesh (its prefab without the hierarchy) takes its whole run, MeshInfo +4 the first meshlet and +8 the count, limit 0.
inline std::vector<CpuMesh> CpuCut(const GroupData& d) {
  std::vector<CpuMesh> out(d.meshes());
  for (uint32_t m = 0; m < d.meshes(); ++m) {
    const size_t rec = size_t{m} * 112;
    CpuMesh& mesh = out[m];
    if (m < d.flat.size() && d.flat[m]) {
      const uint32_t first = LoadAt<uint32_t>(d.mesh_infos, rec + 4), count = LoadAt<uint32_t>(d.mesh_infos, rec + 8);
      for (uint32_t i = 0; i < count; ++i) mesh.meshlets.push_back(first + i);
    } else {
      const uint32_t root = LoadAt<uint32_t>(d.mesh_infos, rec + 12) >> 16;
      const int32_t mip_count = LoadAt<int32_t>(d.mesh_infos, rec + 20);
      const int64_t mip = m < d.mips.size() ? std::min<int64_t>(d.mips[m], std::max(mip_count - 1, 0)) : 0;
      const float limit = LoadAt<float>(d.mesh_infos, rec + 48 + 4 * static_cast<size_t>(mip));
      std::set<uint32_t> selected;
      std::vector<uint32_t> stack = {root};
      while (!stack.empty()) {
        const uint32_t n = stack.back();
        stack.pop_back();
        const size_t node = size_t{n} * 416;
        if (node + 416 > d.nodes.size()) continue;
        for (uint32_t c = 0; c < 8; ++c) {
          const int32_t ref = LoadAt<int32_t>(d.nodes, node + 384 + 4 * c);
          const float error = LoadAt<float>(d.nodes, node + 256 + 16 * c + 12);
          if (ref == -1 || !(limit < error)) continue;
          if (ref < 0) {
            const size_t lod = size_t{static_cast<uint32_t>(ref) & 0x7FFFFFFFu} * 16;
            if (lod + 2 > d.lod_groups.size()) continue;
            const int32_t first = d.lod_groups[lod], count = d.lod_groups[lod + 1];
            for (int64_t entry = first; entry < int64_t{first} + count; ++entry) {
              if (entry < 0 || static_cast<size_t>(entry) >= d.group_indices.size()) continue;
              const uint32_t meshlet = d.group_indices[static_cast<size_t>(entry)];
              if (meshlet < d.own_error.size() && d.own_error[meshlet] <= limit) selected.insert(meshlet);
            }
          } else {
            stack.push_back(static_cast<uint32_t>(ref));
          }
        }
      }
      memcpy(&mesh.limit_bits, &limit, 4);
      mesh.meshlets.assign(selected.begin(), selected.end());
    }
    for (const uint32_t meshlet : mesh.meshlets)
      if (size_t{meshlet} * 4 + 3 < d.meshlets.size()) mesh.triangles += d.meshlets[size_t{meshlet} * 4 + 2];
  }
  return out;
}

// tools/export_chain_reference.py: the triangles of a mesh's cut from the base pass's arrays, three mesh-space
// positions each.
inline std::vector<Triangle> CpuDecode(const GroupData& d, const std::vector<uint32_t>& meshlets) {
  std::vector<Triangle> triangles;
  for (const uint32_t meshlet : meshlets) {
    const uint32_t vertex_offset = d.meshlets[size_t{meshlet} * 4 + 1], count = d.meshlets[size_t{meshlet} * 4 + 2],
                   triangle_offset = d.meshlets[size_t{meshlet} * 4 + 3];
    for (uint32_t t = 0; t < count; ++t) {
      const uint32_t packed = d.prims[size_t{triangle_offset} + t];
      Triangle tri{};
      for (int k = 0; k < 3; ++k) {
        const uint32_t vertex = d.uvi[size_t{vertex_offset} + ((packed >> (10 * k)) & 1023u)];
        memcpy(tri.data() + 12 * k, d.positions.data() + size_t{vertex} * 12, 12);
      }
      triangles.push_back(tri);
    }
  }
  return triangles;
}

// The same with each vertex's first UV (0 past the UV array, as the decode).
inline std::vector<TriangleUv> CpuDecodeUv(const GroupData& d, const std::vector<uint32_t>& meshlets) {
  std::vector<TriangleUv> triangles;
  for (const uint32_t meshlet : meshlets) {
    const uint32_t vertex_offset = d.meshlets[size_t{meshlet} * 4 + 1], count = d.meshlets[size_t{meshlet} * 4 + 2],
                   triangle_offset = d.meshlets[size_t{meshlet} * 4 + 3];
    for (uint32_t t = 0; t < count; ++t) {
      const uint32_t packed = d.prims[size_t{triangle_offset} + t];
      TriangleUv tri{};
      for (int k = 0; k < 3; ++k) {
        const uint32_t vertex = d.uvi[size_t{vertex_offset} + ((packed >> (10 * k)) & 1023u)];
        memcpy(tri.data() + 12 * k, d.positions.data() + size_t{vertex} * 12, 12);
        if (size_t{vertex} * 4 + 4 <= d.texcoords.size())
          memcpy(tri.data() + 36 + 4 * k, d.texcoords.data() + size_t{vertex} * 4, 4);
      }
      triangles.push_back(tri);
    }
  }
  return triangles;
}

// Whether the manager's origin for the group is the main view's culling pass's (its culling groups' +4096: the base
// pass's too wherever both have the group; never a shadow view's, session 32), bit for bit.
inline bool OriginIsTheCullingPasss(capture::Manager& manager, const FakeGame& game, uint64_t fingerprint,
                                    std::string* got) {
  capture::Manager::GroupView view;
  const auto& culled = game.expected[static_cast<int>(PassKind::kCulling)].elements;
  const auto it =
      std::find_if(culled.begin(), culled.end(), [&](const auto& kv) { return kv.second.fingerprint == fingerprint; });
  if (!manager.GroupOf(fingerprint, &view) || it == culled.end()) return false;
  char text[96];
  std::snprintf(text, sizeof(text), "%.1f %.1f %.1f", view.origin[0], view.origin[1], view.origin[2]);
  *got = text;
  return view.has_origin && memcmp(view.origin, it->second.origin, 12) == 0;
}

// The generation in use of a group against the references for its mips now: every copied array bit for bit (the LOD
// pass's only when the group has the hierarchy), the cut mesh by mesh, the decode and its UVs; per mesh the hash of its
// stored triangles (as stored, unsorted) into `stored`. `phase` names it in the failures and the summary line.
inline void VerifyGroup(Gpu& gpu, capture::Manager& manager, const FakeGame& game, Checks& check, const GroupData& d,
                        const std::vector<CpuMesh>& cut, std::vector<uint64_t>* stored, const std::string& phase,
                        const std::vector<uint32_t>* stored_mips = nullptr) {
  const int wrong_before = check.wrong;
  const std::string name = phase + " group " + std::to_string(d.element);
  // A previously verified cut can be selected again without overwriting
  // the copied mip table. Check the actual copy in either case.
  const struct {
    PassKind kind;
    uint32_t first, last;
  } copies[] = {{PassKind::kCulling, 0, 3}, {PassKind::kLod, 1, 2}, {PassKind::kMeshlet, 1, 2}};
  for (const auto& c : copies) {
    if (c.kind == PassKind::kLod && !d.lod_prefabs) continue;
    for (uint32_t a = c.first; a <= c.last; ++a) {
      uint32_t offset = 0, bytes = 0;
      std::vector<uint8_t> want = GroupArray(game, c.kind, a, d.elements[static_cast<int>(c.kind)]);
      if (stored_mips && c.kind == PassKind::kCulling && a == 3) {
        want.resize(stored_mips->size() * sizeof(uint32_t));
        memcpy(want.data(), stored_mips->data(), want.size());
      }
      if (!manager.CopyOf(d.fingerprint, c.kind, a, &offset, &bytes)) {
        check(false, name + " " + PassName(c.kind) + " array " + std::to_string(a) + ": no copy");
        continue;
      }
      const std::vector<uint8_t> copied = gpu.Read(manager.copies(), size_t{offset} + bytes);
      check(bytes == want.size() && memcmp(copied.data() + offset, want.data(), bytes) == 0,
            name + " " + PassName(c.kind) + " array " + std::to_string(a) + " differs");
    }
  }
  // The cut, mesh by mesh: its error limit and its meshlets.
  capture::Manager::CutView cv;
  if (!manager.CutOf(d.fingerprint, &cv)) {
    check(false, name + ": not cut");
    return;
  }
  const std::vector<uint8_t> runs = gpu.Read(manager.work_buffer(), size_t{cv.runs} + 16 * cv.mesh_count);
  const std::vector<uint8_t> entries = gpu.Read(manager.work_buffer(), size_t{cv.entries} + 8 * cv.capacity);
  int cut_wrong = 0;
  check(cv.mesh_count == cut.size(), name + ": " + std::to_string(cv.mesh_count) + " meshes cut");
  for (uint32_t m = 0; m < cv.mesh_count && m < cut.size(); ++m) {
    const uint32_t n = LoadAt<uint32_t>(runs, cv.runs + 16 * size_t{m}),
                   base = LoadAt<uint32_t>(runs, cv.runs + 16 * size_t{m} + 4),
                   limit = LoadAt<uint32_t>(runs, cv.runs + 16 * size_t{m} + 12);
    std::vector<uint32_t> got;
    for (uint32_t i = 0; i < n && base + i < cv.capacity; ++i)
      got.push_back(LoadAt<uint32_t>(entries, cv.entries + 8 * (size_t{base} + i) + 4));
    std::sort(got.begin(), got.end());
    cut_wrong += got != cut[m].meshlets || limit != cut[m].limit_bits;
  }
  check(cut_wrong == 0, name + ": " + std::to_string(cut_wrong) + " meshes cut wrong");
  // The decode, mesh by mesh.
  std::vector<uint32_t> first, triangles;
  if (!manager.SoupOf(d.fingerprint, &first, &triangles)) {
    check(false, name + ": not decoded");
    return;
  }
  uint64_t total = 0;
  size_t end = 0;  // of what the group has in the soup
  for (size_t m = 0; m < triangles.size(); ++m) {
    total += triangles[m];
    end = std::max(end, size_t{first[m]} + triangles[m]);
  }
  const std::vector<uint8_t> soup = gpu.Read(manager.soup(), end * 36);
  const std::vector<uint8_t> uvs = gpu.Read(manager.soup_uv(), end * 12);
  int decode_wrong = 0, uv_wrong = 0;
  stored->assign(triangles.size(), 0);
  for (uint32_t m = 0; m < triangles.size(); ++m) {
    const size_t base = first[m];
    std::vector<Triangle> tris(triangles[m]);
    for (uint32_t t = 0; t < triangles[m]; ++t) memcpy(tris[t].data(), soup.data() + (base + t) * 36, 36);
    (*stored)[m] = Fnv(soup.data() + base * 36, size_t{triangles[m]} * 36);
    const std::vector<Triangle> want = m < cut.size() ? CpuDecode(d, cut[m].meshlets) : std::vector<Triangle>();
    const bool ok = want.size() == tris.size() && SortedHash(want) == SortedHash(tris);
    if (!ok && ++decode_wrong <= 2)
      std::printf("  %s mesh %u: %u triangles, expected %zu\n", name.c_str(), m, triangles[m], want.size());
    // Each triangle with its UVs: the UV soup's slot is the triangle's.
    std::vector<TriangleUv> with_uvs(triangles[m]);
    for (uint32_t t = 0; t < triangles[m]; ++t) {
      memcpy(with_uvs[t].data(), tris[t].data(), 36);
      memcpy(with_uvs[t].data() + 36, uvs.data() + (base + t) * 12, 12);
    }
    const std::vector<TriangleUv> want_uv =
        m < cut.size() ? CpuDecodeUv(d, cut[m].meshlets) : std::vector<TriangleUv>();
    if ((want_uv.size() != with_uvs.size() || SortedHashUv(want_uv) != SortedHashUv(with_uvs)) && ++uv_wrong <= 2)
      std::printf("  %s mesh %u: UVs differ\n", name.c_str(), m);
  }
  check(uv_wrong == 0, name + ": " + std::to_string(uv_wrong) + " meshes with UVs not the game's");
  check(triangles.size() == cut.size() && decode_wrong == 0,
        name + ": " + std::to_string(decode_wrong) + " meshes decoded wrong");
  if (check.wrong != wrong_before) return;
  std::printf(
      "%s: copies identical, %u meshes cut as the reference (%u meshlets), %llu triangles decoded as the "
      "reference, their UVs the game's\n",
      name.c_str(), cv.mesh_count, cv.counters[0], static_cast<unsigned long long>(total));
}

}  // namespace ff7rt::test
