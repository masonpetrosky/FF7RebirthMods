// Validate the live pose pipeline on the complete two-mesh cut before installing the diagnostic.
// SPDX-License-Identifier: MIT
#include "geometry/wind_pose.hpp"

#include <wrl/client.h>

#include <cmath>

#include "capture/group_instances.h"
#include "gpu.hpp"
#include "kEnvironmentWindPlace.h"

// Let the production Place pass consume the generated table. The two
// synthetic visibility blocks keep every real control point except 9.
static bool Place(ff7rt::test::Gpu& gpu, ID3D12Resource* copies, ID3D12Resource* work, ID3D12Resource* records,
                  ID3D12Resource* globals, ID3D12Resource* view, const std::vector<UINT>& arena, UINT table) {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  constexpr UINT points = wind_pose::kPoints;
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i));
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i));
  for (UINT i = 0; i < 2; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, i));
  params.push_back(compute::RootConstants(2, 0, 11));
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pso;
  std::string error;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "shared placement test", &error));
  if (!root) return false;
  pso.Attach(compute::MakePipeline(gpu.device, root.Get(), kEnvironmentWindPlace, sizeof(kEnvironmentWindPlace),
                                   "shared placement test", &error));
  if (!pso) return false;
  std::vector<UINT> scene((FF7RT_PREFABS_AT + 6 * FF7RT_PREFAB_BYTES) / 4);
  scene[1] = points;
  scene[4] = 6;
  for (UINT i = 0; i < 6; ++i) {
    const UINT at = (FF7RT_PREFABS_AT + i * FF7RT_PREFAB_BYTES) / 4;
    scene[at] = 0x1000;
    scene[at + 3] = 2;
  }
  std::vector<UINT> blocks(2 * FF7RT_BLOCK_BYTES / 4);
  for (UINT i = 0; i < points; ++i) {
    if (i == 9) continue;
    const UINT at = (i / 64 * FF7RT_BLOCK_BYTES + FF7RT_BLOCK_LAST_STEPS) / 4;
    blocks[at + (i % 64) / 8] |= 1u << (4 * (i % 8));
  }
  blocks[(FF7RT_BLOCK_BYTES + FF7RT_BLOCK_FIRST) / 4] = 63;
  std::vector<UINT> blank(points * 16, UINT_MAX);
  ComPtr<ID3D12Resource> groups, kept, descs;
  groups.Attach(gpu.Upload(scene));
  kept.Attach(gpu.Default(blocks.data(), blocks.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  descs.Attach(gpu.Default(blank.data(), blank.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  const UINT constants[] = {1, 2, 0, points, 10, (table - 8) * 4, 0, 0, table * 4, ~0u, 0};
  gpu.Run([&](auto* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootShaderResourceView(0, copies->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(1, groups->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(2, records->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(3, descs->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(4, work->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(5, kept->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(6, globals->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(7, view->GetGPUVirtualAddress());
    list->SetComputeRoot32BitConstants(8, 11, constants, 0);
    list->Dispatch(2, 1, 1);
  });
  const auto out = gpu.ReadArray<UINT>(descs.Get(), blank.size());
  UINT count = 0;
  for (UINT i = 0; i < points; ++i) {
    if (i == 9) continue;
    const UINT p = table + i * 4, at = count++ * 16 + 12;
    const bool moving = arena[p + 3] != 0;
    if (out[at] != (0x73000000u | arena[p + 2]) || out[at + 1] != 0x03000000u ||
        out[at + 2] != (moving ? arena[p] : 0x1000u) || out[at + 3] != arena[p + 1])
      return false;
  }
  return std::equal(out.begin() + count * 16, out.end(), blank.begin());
}

int main(int argc, char**) {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  constexpr UINT n = wind_pose::kTriangles, first = wind_pose::kFirst, dst = n + 32;
  const UINT count = argc > 1 ? wind_pose::kShared : 1;
  constexpr UINT points = wind_pose::kPoints;
  const auto levels = test::ReadArray<UINT>("levels.bin");
  const auto rest = test::ReadArray<float>("rest.bin"), expected = test::ReadArray<float>("expected.bin");
  const auto uv = test::ReadArray<UINT>("uv.bin");
  auto arena = test::ReadArray<UINT>("arena.bin");
  const auto copies = test::ReadFile("copies.bin"), view = test::ReadFile("view.bin"),
             globals = test::ReadFile("globals.bin");
  if (rest.size() != n * 12 || expected.size() != count * n * 9 || uv.size() != n * 3 ||
      arena.size() != 300652 + n * 3 || copies.size() != points * 32 + 144 || view.size() < 2784 ||
      globals.size() != 32 || levels.size() != points)
    return 2;
  test::Gpu gpu;
  if (!gpu.Init(true)) return 2;
  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState* pipeline = nullptr;
  std::string error;
  if (!wind_pose::Initialize(gpu.device, &root, &pipeline, &error)) return 2;
  const auto buffer = [&](const auto& v) {
    ComPtr<ID3D12Resource> b;
    b.Attach(gpu.Default(v.data(), v.size() * sizeof(v[0]), 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    return b;
  };
  std::vector<float> positions((dst + count * n) * 9, -999);
  std::vector<UINT> tex((dst + count * n) * 3, UINT_MAX);
  const UINT table = static_cast<UINT>(arena.size()) + 8;
  arena.resize(table + points * 4 + 8, UINT_MAX);
  arena[table - 8] = 1;
  // The second BLAS address crosses 4 GiB. Include guard words around the placement table.
  wind_pose::Params params{0, 300652 * 4, 0,          points * 32, wind_pose::kSecond + 8,    0, dst, 0, {},
                           2, table * 4,  0xfffff000, 7,           count == 1 ? 0u : 3618048u};
  memcpy(params.group_origin, globals.data() + 16, 12);
  for (UINT i = 0; i < n; ++i) {
    const UINT src = i < first ? params.first + i : i - first;
    for (UINT k = 0; k < 3; ++k) {
      memcpy(&positions[src * 9 + k * 3], &rest[i * 12 + k * 4], 12);
      tex[src * 3 + k] = uv[i * 3 + k];
      for (UINT j = 0; j < count; ++j) tex[(dst + j * n + i) * 3 + k] = uv[i * 3 + k];
    }
  }
  auto blank = tex;
  std::fill(blank.begin() + dst * 3, blank.end(), 0);
  auto soup = buffer(positions), uvs = buffer(blank), work = buffer(arena);
  std::vector<UINT> wanted{params.first, 91, 0, 0xc000005c}, colors{777, 888};
  wanted.resize(4 + count * 4);
  colors.resize(2 + count * 2);
  auto records = buffer(wanted), albedo = buffer(colors);
  for (UINT j = 0; j < count; ++j) {
    const UINT base = dst + j * n;
    const UINT rows[] = {base, 91, base + first, 0xc000005c};
    std::copy_n(rows, 4, wanted.begin() + 4 + 4 * j);
    colors[2 + 2 * j] = 777;
    colors[3 + 2 * j] = 888;
  }
  for (UINT i = 0; i < points; ++i) {
    const UINT level = levels[i];
    if (level > count) return 2;
    const UINT64 address = level ? 0x7fffff000ull + (level - 1) * params.blas_stride : 0;
    const UINT row[] = {static_cast<UINT>(address), static_cast<UINT>(address >> 32), level * 2, level ? 2u : 0u};
    std::copy_n(row, 4, arena.begin() + table + 4 * i);
  }
  ComPtr<ID3D12Resource> c, g, v;
  c.Attach(gpu.Upload(copies));
  g.Attach(gpu.Upload(globals));
  v.Attach(gpu.Upload(view));
  gpu.Run([&](auto* list) {
    wind_pose::Record(list, root, pipeline, params, c.Get(), work.Get(), soup.Get(), uvs.Get(), records.Get(),
                      albedo.Get(), g->GetGPUVirtualAddress(), v->GetGPUVirtualAddress());
  });
  const auto actual = gpu.ReadArray<float>(soup.Get(), positions.size());
  if (!std::equal(positions.begin(), positions.begin() + dst * 9, actual.begin()) ||
      gpu.ReadArray<UINT>(uvs.Get(), tex.size()) != tex ||
      gpu.ReadArray<UINT>(records.Get(), wanted.size()) != wanted ||
      gpu.ReadArray<UINT>(albedo.Get(), colors.size()) != colors ||
      gpu.ReadArray<UINT>(work.Get(), arena.size()) != arena)
    return 1;
  float worst = 0;
  for (size_t i = 0; i < expected.size(); ++i) {
    const float delta = std::abs(actual[dst * 9 + i] - expected[i]);
    if (!std::isfinite(delta)) return 1;
    worst = std::max(worst, delta);
  }
  pipeline->Release();
  root->Release();
  if (!Place(gpu, c.Get(), work.Get(), records.Get(), g.Get(), v.Get(), arena, table)) return 1;
  std::printf("%u poses: maximum component error %.6f cm, records, UVs and placement descriptors match\n", count,
              worst);
  return worst > 0.002f || gpu.DebugErrors() ? 1 : 0;
}
