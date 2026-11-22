// The AO pass's compute forms (src/ao.hlsl, Trace and its DETAIL variant) for the offline tests (tests/ao_test.cpp,
// tests/probes_test.cpp): sun_shadow.hlsl's compute bindings without its light (the table t0-t2: the scene depth and
// G-buffers A and B; t3-t6: the scene's TLAS, records, UV soup and masks; Out u0; the View b1; the constants b0
// space99, as the game form's (src/screen_pass.cpp, PackConstants) with Out's pitch in [4]; Detail u1).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <string>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"
#include "kAoTrace.h"
#include "kAoTraceDetail.h"
#include "screen_pass.hpp"

namespace ff7rt::test {

class AoTrace {
 public:
  // What the pass reads.
  struct Scene {
    ID3D12DescriptorHeap* heap = nullptr;    // holds the table; bound for the pass
    D3D12_GPU_DESCRIPTOR_HANDLE table = {};  // three descriptors: the scene depth, G-buffers A and B
    D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0, view = 0;
    uint32_t width = 0, height = 0;          // the view rect's (and Out's pitch: a float a pixel)
  };

  AoTrace() = default;
  AoTrace(const AoTrace&) = delete;
  AoTrace& operator=(const AoTrace&) = delete;
  ~AoTrace() {
    for (IUnknown* p : {static_cast<IUnknown*>(trace), static_cast<IUnknown*>(detail), static_cast<IUnknown*>(root),
                        static_cast<IUnknown*>(dummy_)})
      if (p != nullptr) p->Release();
  }

  bool Initialize(Gpu& gpu, std::string* error) {
    D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                     D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
    const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
    std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootTable(&range)};
    for (UINT i = 1; i <= 4; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
    params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
    params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
    params.push_back(compute::RootConstants(0, 99, screen::kConstants));
    params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));  // DETAIL's u1
    root = compute::MakeRootSignature(gpu.device, params, "ao", error);
    if (root == nullptr) return false;
    trace = compute::MakePipeline(gpu.device, root, kAoTrace, sizeof(kAoTrace), "ao", error);
    detail = compute::MakePipeline(gpu.device, root, kAoTraceDetail, sizeof(kAoTraceDetail), "ao (detail)", error);
    dummy_ = gpu.Uav(256);
    return trace != nullptr && detail != nullptr && dummy_ != nullptr;
  }

  // Records the pass over the view rect: `ao`'s rays and frame, its radius (or its probes' rule), biases, trace mask
  // and alpha limits; into `out` (a float a pixel, UNORDERED_ACCESS); with `detail_out` the DETAIL form (16 bytes a
  // pixel), `first_draw` the TLAS's first character or prop instance.
  void Record(ID3D12GraphicsCommandList* list, const Scene& s, const screen::Inputs& ao, D3D12_GPU_VIRTUAL_ADDRESS out,
              D3D12_GPU_VIRTUAL_ADDRESS detail_out = 0, uint32_t first_draw = 0) const {
    ID3D12DescriptorHeap* heaps[] = {s.heap};
    list->SetDescriptorHeaps(1, heaps);
    list->SetComputeRootSignature(root);
    list->SetPipelineState(detail_out != 0 ? detail : trace);
    list->SetComputeRootDescriptorTable(0, s.table);
    list->SetComputeRootShaderResourceView(1, s.tlas);
    list->SetComputeRootShaderResourceView(2, s.records);
    list->SetComputeRootShaderResourceView(3, s.uv_soup);
    list->SetComputeRootShaderResourceView(4, s.masks);
    list->SetComputeRootUnorderedAccessView(5, out);
    list->SetComputeRootUnorderedAccessView(8, detail_out != 0 ? detail_out : dummy_->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(6, s.view);
    uint32_t constants[screen::kConstants];
    screen::PackConstants(ao, constants);
    constants[4] = s.width;
    constants[8] = first_draw;  // the detail form's (its strength's place in the game form)
    list->SetComputeRoot32BitConstants(7, screen::kConstants, constants, 0);
    list->Dispatch((s.width + 7) / 8, (s.height + 7) / 8, 1);
  }

  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState* trace = nullptr;
  ID3D12PipelineState* detail = nullptr;

 private:
  ID3D12Resource* dummy_ = nullptr;  // u1 when the form writes no detail
};

}  // namespace ff7rt::test
