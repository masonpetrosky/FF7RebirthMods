// Plumbing shared by our native Direct3D 12 compute passes: root signatures of root descriptors and constants,
// pipelines, barriers.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <string>

namespace ff7rt::compute {

// A root signature of `srvs` root SRVs (t0.., data static while set), `uavs` root UAVs (u0.., volatile) and
// `constants` 32-bit root constants at b0, in that parameter order. Null (and *error set) on failure.
ID3D12RootSignature* MakeRoot(ID3D12Device* device, UINT srvs, UINT uavs, UINT constants, const char* name,
                              std::string* error);

ID3D12PipelineState* MakePipeline(ID3D12Device* device, ID3D12RootSignature* root, const void* code, size_t size,
                                  const char* name, std::string* error);

// A barrier on all unordered accesses.
void UavBarrier(ID3D12GraphicsCommandList* list);

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after);

inline void Release(IUnknown* p) {
  if (p != nullptr) p->Release();
}

}  // namespace ff7rt::compute
