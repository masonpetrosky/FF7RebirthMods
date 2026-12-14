// Offline test of the GPU cut (src/capture_cut.hlsl) on real game data: the culling arrays of a chain's rendering
// groups and the Python cut of every mesh (tools/export_cut_reference.py writes both into one folder): Kalm's (meshes
// with the LOD hierarchy) and the cruise ship's capture 7739's groups whose prefabs have none (flat meshes, session
// 31). The prefabs (g<g>_primitive_infos.bin) are given when the folder has them. cut_test <folder> [--gbv]: for each
// group g<g>_*.bin found, runs the cut, reads it back and compares every mesh's meshlet set with g<g>_expected.bin
// (every entry of a mesh's run must name that mesh), with the Direct3D 12 debug layer. Exit code 0 when every mesh
// matches. SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "capture.hpp"
#include "gpu.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: cut_test <folder written by export_cut_reference.py> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path folder = argv[1];
  ff7rt::test::Gpu gpu;
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  if (!ff7rt::capture::Initialize(gpu.device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }

  int groups = 0, meshes_checked = 0, meshes_wrong = 0;
  uint64_t meshlets_total = 0;
  for (int g = 0; g < 256; ++g) {
    const auto file = [&](const char* name) { return folder / ("g" + std::to_string(g) + "_" + name + ".bin"); };
    if (!std::filesystem::exists(file("expected"))) continue;
    ++groups;
    const std::vector<uint8_t> mesh_infos = ff7rt::test::ReadFile(file("mesh_infos")),
                               current_mips = ff7rt::test::ReadFile(file("current_mips")),
                               nodes = ff7rt::test::ReadFile(file("nodes")),
                               lod_groups = ff7rt::test::ReadFile(file("lod_groups")),
                               group_indices = ff7rt::test::ReadFile(file("group_indices")),
                               cull_data = ff7rt::test::ReadFile(file("cull_data")),
                               primitive_infos = std::filesystem::exists(file("primitive_infos"))
                                                     ? ff7rt::test::ReadFile(file("primitive_infos"))
                                                     : std::vector<uint8_t>{};
    const std::vector<uint32_t> expected = ff7rt::test::ReadArray<uint32_t>(file("expected"));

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
    in.mip_count = static_cast<uint32_t>(current_mips.size() / 4);
    in.node_count = static_cast<uint32_t>(nodes.size() / 416);
    in.lod_group_count = static_cast<uint32_t>(lod_groups.size() / 64);
    in.index_count = static_cast<uint32_t>(group_indices.size() / 4);
    in.meshlet_count = static_cast<uint32_t>(cull_data.size() / 68);

    ff7rt::capture::CutOutputs out;
    out.capacity = std::max<uint32_t>(in.meshlet_count, 1);
    ID3D12Resource* o_meshes = gpu.Uav(size_t{in.mesh_count} * 16);
    ID3D12Resource* o_meshlets = gpu.Uav(size_t{out.capacity} * 8);
    ID3D12Resource* o_counters = gpu.Uav(16);
    out.meshes = o_meshes->GetGPUVirtualAddress();
    out.meshlets = o_meshlets->GetGPUVirtualAddress();
    out.counters = o_counters->GetGPUVirtualAddress();
    gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordCut(list, in, out); });

    const std::vector<uint32_t> counters = gpu.ReadArray<uint32_t>(o_counters, 4);
    const std::vector<uint32_t> meshes = gpu.ReadArray<uint32_t>(o_meshes, size_t{in.mesh_count} * 4);
    const std::vector<uint32_t> entries = gpu.ReadArray<uint32_t>(o_meshlets, size_t{out.capacity} * 2);
    size_t at = 1;
    int wrong = 0, flat = 0;  // flat: runs stored with root kFlatRoot (capture_cut.hlsl)
    for (uint32_t m = 0; m < in.mesh_count && m < expected[0]; ++m) {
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
    meshes_wrong += wrong;
    meshlets_total += counters[0];
    std::printf(
        "group %d: %u meshes (%d flat), %u meshlets taken, %u did not fit, %u with a bad reference, deepest "
        "stack %u; %d meshes differ\n",
        g, in.mesh_count, flat, counters[0], counters[1], counters[2], counters[3], wrong);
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
