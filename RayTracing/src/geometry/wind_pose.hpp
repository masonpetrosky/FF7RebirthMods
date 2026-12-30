// Diagnostic Costa palm poses. Source vertices and mesh records remain untouched.
// SPDX-License-Identifier: MIT
#pragma once
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "kWindPose.h"

namespace ff7rt::wind_pose {
constexpr UINT kFirst = 50344, kSecond = 9591, kTriangles = kFirst + kSecond;
constexpr UINT kPoints = 97, kShared = 4;
struct Params {
  UINT cache, indices, point, primitive;
  UINT first, second, destination, records_first;
  float group_origin[3];
  UINT records_out;
  UINT placements_out, blas_low, blas_high, blas_stride;  // zero stride selects the single exact pose
};
static_assert(sizeof(Params) == 64);

inline bool Initialize(ID3D12Device* device, ID3D12RootSignature** root, ID3D12PipelineState** pso,
                       std::string* error) {
  std::vector<D3D12_ROOT_PARAMETER1> params{compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0)};
  for (UINT i = 0; i < 5; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(2, 0, 16));
  *root = compute::MakeRootSignature(device, params, "wall palm pose", error);
  if (!*root) return false;
  *pso = compute::MakePipeline(device, *root, kWindPose, sizeof(kWindPose), "wall palm pose", error);
  return *pso != nullptr;
}

inline void Record(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* pso,
                   const Params& params, ID3D12Resource* copies, ID3D12Resource* arena, ID3D12Resource* soup,
                   ID3D12Resource* uv, ID3D12Resource* records, ID3D12Resource* albedo, UINT64 globals, UINT64 view) {
  compute::UavBarrier(list);
  list->SetComputeRootSignature(root);
  list->SetPipelineState(pso);
  list->SetComputeRootShaderResourceView(0, copies->GetGPUVirtualAddress());
  UINT i = 1;
  for (auto* b : {arena, soup, uv, records, albedo})
    list->SetComputeRootUnorderedAccessView(i++, b->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(6, globals);
  list->SetComputeRootConstantBufferView(7, view);
  list->SetComputeRoot32BitConstants(8, 16, &params, 0);
  list->Dispatch((kTriangles + 63) / 64, params.blas_stride ? kShared : 1, 1);
  compute::UavBarrier(list);
}

inline D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS Inputs(UINT64 soup,
                                                                   std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>* descs,
                                                                   bool updatable) {
  return accel::BlasInputs(
      {{soup, kFirst}, {soup + kFirst * 36, kSecond}}, descs,
      updatable ? accel::kCharacterBlas : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
      D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
}
}  // namespace ff7rt::wind_pose
