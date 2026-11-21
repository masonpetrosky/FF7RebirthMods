// SPDX-License-Identifier: MIT

#include "gi.hpp"

#include <vector>

#include "compute.hpp"
#include "kGiMarker.h"

namespace ff7rt::gi {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_marker = nullptr;

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // One table: B's UAV, the game's descriptor (volatile: the game writes it into its own heap for each dispatch).
  static const D3D12_DESCRIPTOR_RANGE1 b = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0,
                                            D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE |
                                                D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                                            0};
  g_root = compute::MakeRootSignature(device, {compute::RootTable(&b)}, "the ambient light's", error);
  if (g_root == nullptr) return false;
  g_marker = compute::MakePipeline(device, g_root, kGiMarker, sizeof(kGiMarker), "the ambient light's marker", error);
  return g_marker != nullptr;
}

void Shutdown() {
  compute::Release(g_marker);
  compute::Release(g_root);
  g_marker = nullptr;
  g_root = nullptr;
}

bool ready() { return g_marker != nullptr; }

void Record(ID3D12GraphicsCommandList* list, Mode mode, D3D12_GPU_DESCRIPTOR_HANDLE b, uint32_t width,
            uint32_t height) {
  if (mode != Mode::kMarker || g_marker == nullptr || width == 0 || height == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(0, b);
  list->SetPipelineState(g_marker);
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);  // gi.hlsl's [numthreads(8, 8, 1)]
}

}  // namespace ff7rt::gi
