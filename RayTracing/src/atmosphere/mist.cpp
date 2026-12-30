// SPDX-License-Identifier: MIT

#include "atmosphere/mist.hpp"

#include <iterator>
#include <vector>

#include "gpu/compute.hpp"
#include "kMistFill.h"

namespace ff7rt::mist {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_fill = nullptr;
enum Param : UINT { kLight, kTakes, kView, kGrid, kConstants };
constexpr uint32_t kVolume = 8;  // D3D_SRV_DIMENSION_TEXTURE3D

}  // namespace

bool IsMistPass(const void* code, size_t size) {
  return ff7r::ContainsName(code, size, "RWIntegratedScatteringVolumeA") &&
         ff7r::ContainsName(code, size, "LightScatteringB");
}

bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Bindings* out, std::string* why) {
  const char* names[3] = {"LightScatteringA", "LightScatteringB", "View"};
  ff7r::ResourceInfo infos[3];
  if (!reflection.DescribeResources(code, size, names, 3, infos)) {
    *why = "its volumes or its View are not there";
    return false;
  }
  if (infos[0].dimension != kVolume || infos[1].dimension != kVolume) {
    *why = "its volumes are none (dimensions " + std::to_string(infos[0].dimension) + " and " +
           std::to_string(infos[1].dimension) + ")";
    return false;
  }
  *out = {infos[0].binding, infos[1].binding, infos[2].binding};
  return true;
}

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // The game writes its descriptors as it goes: volatile.
  D3D12_DESCRIPTOR_RANGE1 ranges[2];
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 2; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  params.push_back(compute::RootConstants(0, 99, 2));
  D3D12_STATIC_SAMPLER_DESC clamp = {};
  clamp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  clamp.AddressU = clamp.AddressV = clamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  clamp.MaxLOD = D3D12_FLOAT32_MAX;
  clamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  g_root = compute::MakeRootSignature(device, params, "the mist's", error, D3D12_ROOT_SIGNATURE_FLAG_NONE, &clamp);
  if (g_root == nullptr) return false;
  g_fill = compute::MakePipeline(device, g_root, kMistFill, sizeof(kMistFill), "the mist's grid", error);
  return g_fill != nullptr;
}

void Shutdown() {
  compute::Release(g_fill);
  compute::Release(g_root);
  g_fill = nullptr;
  g_root = nullptr;
}

bool ready() {
  return g_fill != nullptr;
}

void Record(ID3D12GraphicsCommandList* list, const Inputs& in) {
  if (g_fill == nullptr) return;
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(kLight, in.light);
  list->SetComputeRootDescriptorTable(kTakes, in.takes);
  list->SetComputeRootConstantBufferView(kView, in.view);
  list->SetComputeRootUnorderedAccessView(kGrid, in.grid);
  const uint32_t constants[2] = {in.frame, in.flags};
  list->SetComputeRoot32BitConstants(kConstants, static_cast<UINT>(std::size(constants)), constants, 0);
  list->SetPipelineState(g_fill);
  list->Dispatch(kMistLevels * kMistCells / 64, 1, 1);  // mist.hlsl's [numthreads(4, 4, 4)]
}

}  // namespace ff7rt::mist
