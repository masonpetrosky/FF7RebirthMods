// Offline test of the GPU cut (src/capture/capture_cut.hlsl) on real game data: the culling arrays of a chain's
// rendering groups and the Python cut of every mesh (tools/export_cut_reference.py writes both into one folder): Kalm's
// (meshes with the LOD hierarchy) and the cruise ship's capture 7739's groups whose prefabs have none (flat meshes,
// session 31). The prefabs (g<g>_primitive_infos.bin) are given when the folder has them. cut_test <folder> [--gbv]:
// for each group g<g>_*.bin found, runs the cut, reads it back and compares every mesh's meshlet set with
// g<g>_expected.bin (every entry of a mesh's run must name that mesh), with the Direct3D 12 debug layer. Exit code 0
// when every mesh matches. SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "capture/capture.hpp"
#include "gpu.hpp"
#include "grass_lod.hpp"

namespace {
struct CutCase {
  std::vector<uint8_t> mesh_infos, current_mips, nodes, lod_groups, group_indices, cull_data, primitive_infos;
  std::vector<uint32_t> expected;
};

// Six meshes exercise the production traversal without exported game data. Each expected
// list is specified directly, independent of the GPU tree walk. The last two runs are invalid.
CutCase GeneratedCut() {
  CutCase c;
  c.mesh_infos.resize(6 * 112);
  c.current_mips.resize(6 * 4);
  c.nodes.resize(2 * 416);
  c.lod_groups.resize(64);
  c.group_indices.resize(4 * 4);
  c.cull_data.resize(12 * 68);
  c.primitive_infos.resize(2 * 144);
  const auto put = [](auto& buffer, size_t at, auto value) {
    static_assert(sizeof(value) == 4);
    memcpy(buffer.data() + at, &value, 4);
  };
  // Root -> child -> group of four. A child at exactly the error limit is excluded.
  put(c.nodes, 384, 1u);
  put(c.nodes, 268, 3.0f);
  put(c.nodes, 416 + 384, 0x80000000u);
  put(c.nodes, 416 + 268, 3.0f);
  put(c.lod_groups, 4, 4u);
  for (unsigned i = 0; i < 4; ++i) {
    put(c.group_indices, i * 4, i);
    put(c.cull_data, i * 68 + 32, static_cast<float>(i));
  }
  // Limit 1 includes meshlets 0 and 1, an oversized mip clamps to limit 2,
  // and limit 3 rejects the root. Mesh 3 is a nonzero flat interval.
  put(c.mesh_infos, 48, 1.0f);
  put(c.mesh_infos, 112 + 20, 2u);
  put(c.mesh_infos, 112 + 52, 2.0f);
  put(c.current_mips, 4, 99u);
  put(c.mesh_infos, 224 + 48, 3.0f);
  put(c.primitive_infos, 0, 3u);
  put(c.primitive_infos, 4, 4u);
  put(c.primitive_infos, 144, 5u);
  put(c.primitive_infos, 148, 5u);
  put(c.primitive_infos, 156, 2u);
  put(c.mesh_infos, 3 * 112 + 4, 7u);
  put(c.mesh_infos, 3 * 112 + 8, 3u);
  put(c.mesh_infos, 4 * 112 + 4, 11u);
  put(c.mesh_infos, 4 * 112 + 8, 2u);
  put(c.mesh_infos, 5 * 112 + 12, 3u << 16);
  c.expected = {6, 2, 0, 1, 3, 0, 1, 2, 0, 3, 7, 8, 9, 0, 0};
  return c;
}
// One flat run ends exactly at the end of the input. Only the output capacity changes.
// A failed reservation must reject the entire run while reporting the requested count.
CutCase FlatBoundary(bool overflow) {
  CutCase c;
  c.mesh_infos.resize(112);
  c.primitive_infos.resize(144);
  c.cull_data.resize(4 * 68);
  const uint32_t run[] = {1, 3};
  memcpy(c.mesh_infos.data() + 4, run, sizeof(run));
  c.expected = overflow ? std::vector<uint32_t>{1, 0} : std::vector<uint32_t>{1, 3, 1, 2, 3};
  return c;
}

// One four-level grass hierarchy, with a different first resident mip in each case.
// A malformed last cut must leave that choice empty without invalidating the base.
CutCase GrassCuts(unsigned resident, bool malformed) {
  CutCase c;
  c.mesh_infos.resize(112);
  c.current_mips.resize(4);
  c.nodes.resize(416);
  c.lod_groups.resize(4 * 64);
  c.group_indices.resize(40 * 4);
  c.cull_data.resize(40 * 68);
  const auto put = [](auto& data, size_t at, auto value) {
    static_assert(sizeof(value) == 4);
    memcpy(data.data() + at, &value, 4);
  };
  put(c.current_mips, 0, resident);
  put(c.mesh_infos, 0, 5u);
  put(c.mesh_infos, 8, 40u);
  put(c.mesh_infos, 20, 4u);
  constexpr unsigned start[] = {0, 17, 29, 35, 40};
  for (unsigned level = 0; level < 4; ++level) {
    put(c.mesh_infos, 48 + level * 4, static_cast<float>(level));
    put(c.nodes, 384 + level * 4, 0x80000000u | level);
    put(c.nodes, 268 + level * 16, float(level + 1));
    put(c.lod_groups, level * 64, start[level]);
    put(c.lod_groups, level * 64 + 4, start[level + 1] - start[level] - unsigned(malformed && level == 3));
    for (unsigned i = start[level]; i < start[level + 1]; ++i) {
      put(c.group_indices, i * 4, i);
      put(c.cull_data, i * 68 + 32, static_cast<float>(level));
    }
  }
  c.expected = {4};
  for (unsigned run = 0; run < 4; ++run) {
    if ((run != 0 && run <= resident) || (malformed && run == 3)) {
      c.expected.push_back(0);
      continue;
    }
    const unsigned mip = run == 0 ? resident : run;
    c.expected.push_back(start[mip + 1] - start[mip]);
    for (unsigned i = start[mip]; i < start[mip + 1]; ++i) c.expected.push_back(i);
  }
  return c;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: cut_test <folder written by export_cut_reference.py|--generated|--grass FILE> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path folder = argv[1];
  const bool generated = folder == "--generated";
  ff7rt::test::Gpu gpu;
  const bool gbv = argc > 2 && std::string(argv[argc - 1]) == "--gbv";
  if (!gpu.Init(gbv)) return 2;
  if (folder == "--grass") {
    if (argc < 3) return 2;
    const bool ok = ff7rt::test::GrassLod(gpu, argv[2]);
    const UINT64 errors = gpu.DebugErrors();
    std::printf("Grass placement, debug errors %llu\n%s\n", errors, ok && !errors ? "PASS" : "FAIL");
    return ok && !errors ? 0 : 1;
  }
  std::string error;
  if (!ff7rt::capture::Initialize(gpu.device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }

  int groups = 0, meshes_checked = 0, meshes_wrong = 0;
  uint64_t meshlets_total = 0;
  for (int g = 0; g < (generated ? 8 : 256); ++g) {
    const auto file = [&](const char* name) { return folder / ("g" + std::to_string(g) + "_" + name + ".bin"); };
    if (!generated && !std::filesystem::exists(file("expected"))) continue;
    ++groups;
    CutCase fixture;
    auto& [mesh_infos, current_mips, nodes, lod_groups, group_indices, cull_data, primitive_infos, expected] = fixture;
    const bool grass = generated && g >= 3;
    if (grass) {
      fixture = GrassCuts(g == 7 ? 0u : unsigned(g - 3), g == 7);
    } else if (generated) {
      fixture = g == 0 ? GeneratedCut() : FlatBoundary(g == 2);
    } else {
      mesh_infos = ff7rt::test::ReadFile(file("mesh_infos"));
      current_mips = ff7rt::test::ReadFile(file("current_mips"));
      nodes = ff7rt::test::ReadFile(file("nodes"));
      lod_groups = ff7rt::test::ReadFile(file("lod_groups"));
      group_indices = ff7rt::test::ReadFile(file("group_indices"));
      cull_data = ff7rt::test::ReadFile(file("cull_data"));
      if (std::filesystem::exists(file("primitive_infos")))
        primitive_infos = ff7rt::test::ReadFile(file("primitive_infos"));
      expected = ff7rt::test::ReadArray<uint32_t>(file("expected"));
    }
    if (mesh_infos.empty() || mesh_infos.size() % 112 || expected.empty() ||
        expected.front() != mesh_infos.size() / 112 + (grass ? 3 : 0)) {
      std::fprintf(stderr, "group %d: missing or inconsistent mesh count\n", g);
      return 2;
    }

    ff7rt::capture::CutInputs in;
    // (An empty array is uploaded as 4 zero bytes: a buffer needs a size; its count stays 0.)
    const auto upload = [&](const std::vector<uint8_t>& data) {
      return gpu.Upload(data.empty() ? std::vector<uint8_t>(4) : data);
    };
    ID3D12Resource* inputs[7] = {upload(mesh_infos),     upload(current_mips),  upload(nodes),
                                 upload(lod_groups),     upload(group_indices), upload(cull_data),
                                 upload(primitive_infos)};
    in.mesh_infos = inputs[0]->GetGPUVirtualAddress();
    in.current_mips = inputs[1]->GetGPUVirtualAddress();
    in.nodes = inputs[2]->GetGPUVirtualAddress();
    in.lod_groups = inputs[3]->GetGPUVirtualAddress();
    in.group_indices = inputs[4]->GetGPUVirtualAddress();
    in.cull_data = inputs[5]->GetGPUVirtualAddress();
    in.primitive_infos = inputs[6]->GetGPUVirtualAddress();
    in.prefab_count = static_cast<uint32_t>(primitive_infos.size() / 144);
    in.mesh_count = static_cast<uint32_t>(mesh_infos.size() / 112);
    if (grass) in.detail_mesh = 0;
    in.mip_count = static_cast<uint32_t>(current_mips.size() / 4);
    in.node_count = static_cast<uint32_t>(nodes.size() / 416);
    in.lod_group_count = static_cast<uint32_t>(lod_groups.size() / 64);
    in.index_count = static_cast<uint32_t>(group_indices.size() / 4);
    in.meshlet_count = static_cast<uint32_t>(cull_data.size() / 68);

    ff7rt::capture::CutOutputs out;
    out.capacity = generated && !grass && g ? (g == 1 ? 3u : 2u) : std::max<uint32_t>(in.meshlet_count, 1);
    ID3D12Resource* o_meshes = gpu.Uav(size_t{in.Runs()} * 16);
    ID3D12Resource* o_meshlets = gpu.Uav(size_t{out.capacity} * 8);
    ID3D12Resource* o_counters = gpu.Uav(20);
    out.marker = 0xACED0000u + g;
    out.meshes = o_meshes->GetGPUVirtualAddress();
    out.meshlets = o_meshlets->GetGPUVirtualAddress();
    out.counters = o_counters->GetGPUVirtualAddress();
    gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordCut(list, in, out); });

    const std::vector<uint32_t> counters = gpu.ReadArray<uint32_t>(o_counters, 5);
    const std::vector<uint32_t> meshes = gpu.ReadArray<uint32_t>(o_meshes, size_t{in.Runs()} * 4);
    const std::vector<uint32_t> entries = gpu.ReadArray<uint32_t>(o_meshlets, size_t{out.capacity} * 2);
    size_t at = 1;
    int wrong = 0, flat = 0;  // flat: runs stored with root kFlatRoot (capture_cut.hlsl)
    for (uint32_t m = 0; m < in.Runs() && m < expected[0]; ++m) {
      if (at >= expected.size() || expected[at] > expected.size() - at - 1) return 2;
      const uint32_t n = expected[at];
      std::vector<uint32_t> want(expected.begin() + at + 1, expected.begin() + at + 1 + n);
      at += 1 + n;
      const uint32_t got_n = meshes[m * 4], got_base = meshes[m * 4 + 1];
      std::vector<uint32_t> got;
      bool own = true;
      for (uint32_t i = 0; i < got_n; ++i) {
        const size_t entry = (size_t{got_base} + i) * 2;
        if (entry + 1 >= entries.size()) {
          own = false;
          break;
        }
        own = own && entries[entry] == m;
        got.push_back(entries[entry + 1]);
      }
      std::sort(got.begin(), got.end());
      ++meshes_checked;
      if (got != want || !own) {
        ++wrong;
        float limit;
        memcpy(&limit, &meshes[m * 4 + 3], 4);
        if (wrong <= 3)
          std::printf("  group %d mesh %u: GPU %u meshlets, expected %u (root %u, limit %g)\n", g, m, got_n, n,
                      meshes[m * 4 + 2], limit);
      }
      flat += meshes[m * 4 + 2] == 0xFFFFFFFFu;
    }
    if (at != expected.size()) return 2;
    if (counters[4] != out.marker ||
        (generated && g == 0 &&
         (flat != 2 || counters[0] != 8 || counters[1] != 0 || counters[2] != 2 || counters[3] != 1)) ||
        (grass && (flat || counters[0] != expected.size() - 5 || counters[1] || counters[2] || counters[3])) ||
        (generated && !grass && g != 0 &&
         (flat != 1 || counters[0] != 3 || counters[1] != unsigned(g == 2) || counters[2] || counters[3]))) {
      std::fprintf(stderr, "unexpected traversal counters\n");
      ++wrong;
    }
    meshes_wrong += wrong;
    meshlets_total += counters[0];
    std::printf(
        "group %d: %u meshes (%d flat), %u meshlets taken, %u did not fit, %u with a bad reference, deepest "
        "stack %u; %d meshes differ\n",
        g, in.Runs(), flat, counters[0], counters[1], counters[2], counters[3], wrong);
    for (ID3D12Resource* r : {o_counters, o_meshlets, o_meshes}) r->Release();
    for (ID3D12Resource* r : inputs) r->Release();
  }
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = groups > 0 && meshes_wrong == 0 && errors == 0;
  std::printf("%d groups, %d meshes, %llu meshlets; meshes that differ: %d; debug layer errors: %llu%s\n%s\n", groups,
              meshes_checked, static_cast<unsigned long long>(meshlets_total), meshes_wrong,
              static_cast<unsigned long long>(errors), gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  ff7rt::capture::Shutdown();
  return pass ? 0 : 1;
}
