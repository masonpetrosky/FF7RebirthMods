// A separate root signature for the opt-in base pass diagnostic. Eight individual views,
// each already used by the matched mesh shader. No heap changes or descriptor writes.
// SPDX-License-Identifier: MIT
#pragma once

#include "gpu/compute.hpp"
#include "kWindProbe.h"
#include "kWindPublish.h"
#include "kWindStage.h"

namespace ff7rt::wind_probe {

constexpr UINT kCacheBytes = 8 * (12 * 10257 * 2 + 49102 + 5382);  // staging and verified halves

inline bool Initialize(ID3D12Device* device, ID3D12RootSignature** root, ID3D12PipelineState** pipeline,
                       std::string* error, ID3D12PipelineState** publish = nullptr) {
  D3D12_DESCRIPTOR_RANGE1 ranges[8] = {};
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 8; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(2, 0, 1));
  if (publish) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1));
  *root = compute::MakeRootSignature(device, params, "wind probe", error);
  if (!*root) return false;
  if (publish) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS caps{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &caps, sizeof(caps))) ||
        caps.TiledResourcesTier < D3D12_TILED_RESOURCES_TIER_2) {
      *error = "Wind staging needs tiled resources tier 2";
      return false;
    }
    *publish = compute::MakePipeline(device, *root, kWindPublish, sizeof(kWindPublish), "wind publish", error);
    if (!*publish) return false;
    *pipeline = compute::MakePipeline(device, *root, kWindStage, sizeof(kWindStage), "wind stage", error);
  } else {
    *pipeline = compute::MakePipeline(device, *root, kWindProbe, sizeof(kWindProbe), "wind probe", error);
  }
  return *pipeline != nullptr;
}

inline void Record(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* pipeline,
                   const D3D12_GPU_DESCRIPTOR_HANDLE (&tables)[8], UINT64 survey, UINT64 globals, UINT64 view,
                   UINT element, ID3D12PipelineState* publish = nullptr, UINT64 cache = 0) {
  compute::UavBarrier(list);
  list->SetComputeRootSignature(root);
  list->SetPipelineState(pipeline);
  for (UINT i = 0; i < 8; ++i) list->SetComputeRootDescriptorTable(i, tables[i]);
  list->SetComputeRootUnorderedAccessView(8, survey);
  list->SetComputeRootConstantBufferView(9, globals);
  list->SetComputeRootConstantBufferView(10, view);
  list->SetComputeRoot32BitConstant(11, element, 0);
  if (publish) list->SetComputeRootUnorderedAccessView(12, cache);
  list->Dispatch(64, 1, 1);
  compute::UavBarrier(list);
  if (publish) {
    list->SetPipelineState(publish);
    list->Dispatch(64, 1, 1);
    compute::UavBarrier(list);
  }
}

}  // namespace ff7rt::wind_probe
