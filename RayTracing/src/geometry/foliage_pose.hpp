// Bounded wind for three weighted plants and a tree with per-vertex offsets. All poses are private to one scene region.
// SPDX-License-Identifier: MIT
#pragma once
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "kFoliagePose.h"
#include "kFoliagePublish.h"
#include "kFoliageSelect.h"
#include "kFoliageStage.h"

namespace ff7rt::foliage {
constexpr UINT kHalf = 17784 * 4, kSlots[] = {2, 1, 3, 1}, kMesh[] = {7, 12, 13};
constexpr UINT kTriangles[] = {3007, 8280, 1466}, kSoup[] = {0, 6014, 14294};
constexpr UINT kPoseTriangles = 18692, kPoses = 6;
constexpr UINT kTreeHalf = (32044 + 2 * 12 * 17492) * 4;
constexpr UINT kTreeWood = 22458, kTreeLeaves = 17064, kTreeTriangles = kTreeWood + kTreeLeaves;
constexpr UINT kTreeFlag = 8, kTreePlacements = 15186 * 16, kTreeCache = 2 * kHalf + kTreeHalf;
constexpr UINT kCacheBytes = 2 * (kHalf + kTreeHalf);

struct Params {
  UINT cache, indices, points, primitives;
  UINT source[3], destination;
  float group_origin[3];
  UINT records_first;
  UINT placements, records_out, report, available;
  UINT low, high, reserved[2], strides[3];
};
static_assert(sizeof(Params) == 23 * 4);

inline bool Initialize(ID3D12Device* device, ID3D12RootSignature** cache, ID3D12PipelineState** stage,
                       ID3D12PipelineState** publish, ID3D12RootSignature** root, ID3D12PipelineState** select,
                       ID3D12PipelineState** pose, std::string* error) {
  D3D12_DESCRIPTOR_RANGE1 ranges[4]{};
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 4; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 UINT_MAX,
                 0,
                 9 + i,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1));
  params.push_back(compute::RootConstants(0, 0, 1));
  *cache = compute::MakeRootSignature(device, params, "foliage cache", error);
  if (!*cache) return false;
  *stage = compute::MakePipeline(device, *cache, kFoliageStage, sizeof(kFoliageStage), "foliage stage", error);
  if (!*stage) return false;
  *publish = compute::MakePipeline(device, *cache, kFoliagePublish, sizeof(kFoliagePublish), "foliage publish", error);
  if (!*publish) return false;

  params = {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0)};
  for (UINT i = 0; i < 5; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(2, 0, 23));
  *root = compute::MakeRootSignature(device, params, "foliage wind", error);
  if (!*root) return false;
  *select = compute::MakePipeline(device, *root, kFoliageSelect, sizeof(kFoliageSelect), "foliage select", error);
  if (!*select) return false;
  *pose = compute::MakePipeline(device, *root, kFoliagePose, sizeof(kFoliagePose), "foliage pose", error);
  return *pose != nullptr;
}

inline void Stage(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* stage,
                  ID3D12PipelineState* publish, const D3D12_GPU_DESCRIPTOR_HANDLE* tables, UINT64 survey, UINT64 cache,
                  UINT ready) {
  compute::UavBarrier(list);
  list->SetComputeRootSignature(root);
  for (UINT i = 0; i < 4; ++i) list->SetComputeRootDescriptorTable(i, tables[i]);
  list->SetComputeRootUnorderedAccessView(4, survey);
  list->SetComputeRootUnorderedAccessView(5, cache);
  list->SetComputeRoot32BitConstant(6, ready, 0);
  for (auto* p : {stage, publish}) {
    list->SetPipelineState(p);
    list->Dispatch(4, 1, 1);
    compute::UavBarrier(list);
  }
}

inline void Record(ID3D12GraphicsCommandList* list, ID3D12RootSignature* root, ID3D12PipelineState* select,
                   ID3D12PipelineState* pose, const Params& params, ID3D12Resource* copies, ID3D12Resource* arena,
                   ID3D12Resource* soup, ID3D12Resource* uv, ID3D12Resource* records, ID3D12Resource* albedo,
                   UINT64 globals, UINT64 view) {
  compute::UavBarrier(list);
  list->SetComputeRootSignature(root);
  list->SetComputeRootShaderResourceView(0, copies->GetGPUVirtualAddress());
  UINT i = 1;
  for (auto* b : {arena, soup, uv, records, albedo})
    list->SetComputeRootUnorderedAccessView(i++, b->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(6, globals);
  list->SetComputeRootConstantBufferView(7, view);
  list->SetComputeRoot32BitConstants(8, 23, &params, 0);
  list->SetPipelineState(select);
  const bool tree = params.available == kTreeFlag;
  list->Dispatch(tree ? 1 : 3, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(pose);
  list->Dispatch(((tree ? kTreeTriangles : kTriangles[1]) + 63) / 64, tree ? 1 : kPoses, 1);
  compute::UavBarrier(list);
}

inline auto Inputs(UINT64 soup, UINT part, std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>* descs) {
  if (part == 3)
    return accel::BlasInputs({{soup, kTreeWood}, {soup + kTreeWood * 36, kTreeLeaves}}, descs, accel::kCharacterBlas,
                             D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
  return accel::BlasInputs({{soup, kTriangles[part]}}, descs, accel::kCharacterBlas,
                           D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
}
}  // namespace ff7rt::foliage
