// Called in a temporary directory by tools/rdc/verify_foliage.py.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <fstream>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kFoliageTest.h"

int main() {
  using namespace ff7rt;
  const auto input = test::ReadFile("input.bin");
  const auto wind = test::ReadFile("wind.bin");
  constexpr size_t header = 2816 + 144;
  if (input.size() <= header || (input.size() - header) % 48 || (input.size() - header) / 48 > 65535 * 64 ||
      wind.empty() || wind.size() > UINT32_MAX)
    return 1;
  const UINT n = static_cast<UINT>((input.size() - header) / 48);
  test::Gpu gpu;
  if (!gpu.Init(true)) return 1;
  std::string error;
  auto* root = compute::MakeRoot(gpu.device, 2, 1, 2, "foliage", &error);
  auto* pipeline =
      root ? compute::MakePipeline(gpu.device, root, kFoliageTest, sizeof(kFoliageTest), "foliage", &error) : nullptr;
  if (!pipeline) {
    fprintf(stderr, "%s\n", error.c_str());
    compute::Release(root);
    return 1;
  }
  auto* vertices = gpu.Upload(input);
  auto* samples = gpu.Upload(wind);
  auto* clip = gpu.Uav(n * 16, 0xff);
  auto run = [&](UINT bytes, const char* path) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetComputeRootSignature(root);
      list->SetPipelineState(pipeline);
      list->SetComputeRootShaderResourceView(0, vertices->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(1, samples->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, clip->GetGPUVirtualAddress());
      const UINT constants[] = {n, bytes};
      list->SetComputeRoot32BitConstants(3, 2, constants, 0);
      list->Dispatch((n + 63) / 64, 1, 1);
    });
    const auto result = gpu.Read(clip, n * 16);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(result.data()), result.size());
    out.close();
    return out.good() && result.size() == n * 16;
  };
  const bool ok = run(static_cast<UINT>(wind.size()), "clip.bin") && run(0, "rest.bin");
  clip->Release();
  samples->Release();
  vertices->Release();
  pipeline->Release();
  root->Release();
  return ok && !gpu.DebugErrors() ? 0 : 1;
}
