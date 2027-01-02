// Run the production Place pass against the blade placements exported by verify_grass_lod.py.
// SPDX-License-Identifier: MIT
#pragma once

#include <wrl/client.h>

#include "capture/group_instances.h"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kEnvironmentPlace.h"

namespace ff7rt::test {

inline bool GrassLod(Gpu& gpu, const std::filesystem::path& file) {
  using Microsoft::WRL::ComPtr;
  // 160 View rows, Globals, group origin + scale, MeshInfo, resident mip, then each control point and its emitted
  // level.
  const auto data = ReadArray<UINT>(file);
  constexpr UINT view = FF7RT_VIEW_ROWS * 4, info = view + 8, header = info + 29;
  if (data.size() <= header || (data.size() - header) % 9 || (data.size() - header) / 9 > 115357) return false;
  const UINT n = static_cast<UINT>((data.size() - header) / 9), blocks = (n + 63) / 64;
  std::vector<UINT> copies(n * 8 + 28), kept(blocks * FF7RT_BLOCK_BYTES / 4), records(8);
  memcpy(copies.data() + n * 8, &data[info], 112);
  for (UINT i = 0; i < n; ++i) {
    const UINT at = header + i * 9;
    if ((data[at] & 0x3FFFFFFFu) != 5 || data[at + 8] > 3) return false;
    memcpy(copies.data() + i * 8, &data[at], 32);
    const UINT block = (i / 64) * FF7RT_BLOCK_BYTES;
    kept[(block + FF7RT_BLOCK_FIRST) / 4] = i & ~63u;
    kept[(block + FF7RT_BLOCK_LAST_STEPS) / 4 + i % 64 / 8] |= 1u << (4 * (i % 8));
  }
  for (UINT i = 0; i < 4; ++i) records[i * 2 + 1] = 0xC0000001u;  // a cut-out at every level
  std::vector<UINT> scene((FF7RT_PREFABS_AT + 30 * FF7RT_PREFAB_BYTES) / 4);
  scene[1] = n;
  scene[4] = 27;
  memcpy(&scene[5], &data[view + 4], 12);
  scene[(FF7RT_PREFABS_AT + 27 * FF7RT_PREFAB_BYTES) / 4 + 4] = data[view + 7];
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i));
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i));
  for (UINT i = 0; i < 2; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, i));
  params.push_back(compute::RootConstants(2, 0, 7));
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pso;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "grass placement", &error));
  if (!root) return false;
  pso.Attach(compute::MakePipeline(gpu.device, root.Get(), kEnvironmentPlace, sizeof(kEnvironmentPlace),
                                   "grass placement", &error));
  if (!pso) return false;
  ComPtr<ID3D12Resource> input, masks, globals, camera;
  input.Attach(gpu.Upload(copies));
  masks.Attach(gpu.Upload(records));
  UINT origin[64] = {};
  memcpy(origin, data.data() + view, 16);
  globals.Attach(gpu.Upload(origin, sizeof(origin)));
  camera.Attach(gpu.Upload(data.data(), view * 4));
  if (data[info + 28] > 3) return false;
  for (UINT resident = data[info + 28]; resident < 4; ++resident) {
    for (UINT i = 0; i < 4; ++i) {
      const UINT at = (FF7RT_PREFABS_AT + (i ? 26 + i : 5) * FF7RT_PREFAB_BYTES) / 4;
      scene[at] = i && i <= resident ? 0 : (1 + (i ? i : resident)) * 4096;
      scene[at + 2] = i;
      scene[at + 3] = i ? 1 : 0x80000000u | (n * 32);
    }
    ComPtr<ID3D12Resource> table, visible, results, descs;
    table.Attach(gpu.Upload(scene));
    visible.Attach(gpu.Default(kept.data(), kept.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    const UINT step[8] = {1};
    results.Attach(gpu.Default(step, sizeof(step), 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    descs.Attach(gpu.Uav(n * 64));
    const UINT constants[] = {1, blocks, 0, n, 4, 0, 0};
    gpu.Run([&](auto* list) {
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      list->SetComputeRootShaderResourceView(0, input->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(1, table->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(2, masks->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(3, descs->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(4, results->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, visible->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, globals->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(7, camera->GetGPUVirtualAddress());
      list->SetComputeRoot32BitConstants(8, 7, constants, 0);
      list->Dispatch(blocks, 1, 1);
    });
    const auto out = gpu.ReadArray<UINT>(descs.Get(), n * 16);
    UINT wrong = 0;
    for (UINT i = 0; i < n; ++i) {
      const UINT at = i * 16 + 12, level = data[header + i * 9 + 8], record = level > resident ? level : 0;
      if (out[at] != (0x73000000u | record) || out[at + 1] != 0x03000000u ||
          out[at + 2] != (1 + std::max(level, resident)) * 4096 || out[at + 3] != 0)
        ++wrong;
    }
    std::printf("Resident %u: %u wrong BLAS or mask record out of %u\n", resident, wrong, n);
    if (wrong) return false;
  }
  return true;
}

}  // namespace ff7rt::test
