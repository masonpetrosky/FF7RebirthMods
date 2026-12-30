// Validate the live pose pipeline on the complete two-mesh cut before installing the diagnostic.
// SPDX-License-Identifier: MIT
#include "wind_pose.hpp"

#include <wrl/client.h>

#include <cmath>

#include "gpu.hpp"

int main() {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  constexpr UINT n = wind_pose::kTriangles, first = wind_pose::kFirst, dst = n + 32;
  const auto rest = test::ReadArray<float>("rest.bin"), expected = test::ReadArray<float>("expected.bin");
  const auto uv = test::ReadArray<UINT>("uv.bin"), arena = test::ReadArray<UINT>("arena.bin");
  const auto copies = test::ReadFile("copies.bin"), view = test::ReadFile("view.bin"),
             globals = test::ReadFile("globals.bin");
  if (rest.size() != n * 12 || expected.size() != n * 9 || uv.size() != n * 3 || arena.size() != 300652 + n * 3 ||
      copies.size() != 176 || view.size() < 2784 || globals.size() != 32)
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
  std::vector<float> positions((dst + n) * 9, -999);
  std::vector<UINT> tex((dst + n) * 3, UINT_MAX);
  wind_pose::Params params{0, 300652 * 4, 0, 32, wind_pose::kSecond + 8, 0, dst, 0, {}, 2};
  memcpy(params.group_origin, globals.data() + 16, 12);
  for (UINT i = 0; i < n; ++i) {
    const UINT src = i < first ? params.first + i : i - first;
    for (UINT k = 0; k < 3; ++k) {
      memcpy(&positions[src * 9 + k * 3], &rest[i * 12 + k * 4], 12);
      tex[src * 3 + k] = tex[(dst + i) * 3 + k] = uv[i * 3 + k];
    }
  }
  auto blank = tex;
  std::fill(blank.begin() + dst * 3, blank.end(), 0);
  auto soup = buffer(positions), uvs = buffer(blank), work = buffer(arena);
  auto records = buffer(std::vector<UINT>{params.first, 91, 0, 92, 0, 0, 0, 0});
  auto albedo = buffer(std::vector<UINT>{777, 888, 0, 0});
  ComPtr<ID3D12Resource> c, g, v;
  c.Attach(gpu.Upload(copies));
  g.Attach(gpu.Upload(globals));
  v.Attach(gpu.Upload(view));
  gpu.Run([&](auto* list) {
    wind_pose::Record(list, root, pipeline, params, c.Get(), work.Get(), soup.Get(), uvs.Get(), records.Get(),
                      albedo.Get(), g->GetGPUVirtualAddress(), v->GetGPUVirtualAddress());
  });
  const auto actual = gpu.ReadArray<float>(soup.Get(), positions.size());
  const std::vector<UINT> wanted = {params.first, 91, 0, 92, dst, 91, dst + first, 92};
  if (!std::equal(positions.begin(), positions.begin() + dst * 9, actual.begin()) ||
      gpu.ReadArray<UINT>(uvs.Get(), tex.size()) != tex || gpu.ReadArray<UINT>(records.Get(), 8) != wanted ||
      gpu.ReadArray<UINT>(albedo.Get(), 4) != std::vector<UINT>{777, 888, 777, 888} ||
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
  std::printf("Wall pose: maximum component error %.6f cm, records and UVs match\n", worst);
  return worst > 0.002f || gpu.DebugErrors() ? 1 : 0;
}
