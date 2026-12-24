// SPDX-License-Identifier: MIT

#include "bake_grid.hpp"

#include <iterator>
#include <vector>

#include "compute.hpp"
#include "kBakeGridFill.h"

namespace ff7rt::bake_grid {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_fill = nullptr;

// The game's tables, in the order of the parameters: the name SampleGI gives each, the space it has in bake_grid.hlsl,
// and what a resource in it is (D3D12_SHADER_INPUT_BIND_DESC's: a structure's size; else a typed buffer's return type;
// else the dimension).
struct Table {
  const char* name;
  uint32_t space, stride, typed, dimension;
};
constexpr uint32_t kReturnsUint = 4, kReturnsFloat = 5, kBuffer = 1, kCubeArray = 10;
constexpr Table kNames[kTables] = {
    {"PrecomputedLightProbeBoundsInfoSRVs", 20, 144, 0, kBuffer},
    {"PrecomputedLightDataSRVs", 3, 4, 0, kBuffer},
    {"PrecomputedLightProbeSRVs", 5, 32, 0, kBuffer},
    {"PrecomputedLightProbeBoundsSRVs", 7, 48, 0, kBuffer},
    {"PrecomputedLightProbeBoundsIndicesSRVs", 8, 4, 0, kBuffer},
    {"DistanceCubeArray", 10, 0, 0, kCubeArray},
    {"OccluderTrianglesSRVs", 11, 0, kReturnsFloat, kBuffer},
    {"OccluderIndicesSRVs", 12, 0, kReturnsUint, kBuffer},
};

}  // namespace

bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Bindings* out, std::string* why) {
  const char* names[kTables];
  for (uint32_t i = 0; i < kTables; ++i) names[i] = kNames[i].name;
  ff7r::ResourceInfo infos[kTables];
  if (!reflection.DescribeResources(code, size, names, kTables, infos)) {
    *why = "one of its bakes' tables is not there";
    return false;
  }
  for (uint32_t i = 0; i < kTables; ++i) {
    const Table& t = kNames[i];
    if (infos[i].dimension != t.dimension || (t.stride != 0 && infos[i].stride != t.stride) ||
        (t.typed != 0 && infos[i].return_type != t.typed)) {
      *why = std::string(t.name) + " is not as we know it (dimension " + std::to_string(infos[i].dimension) +
             ", stride " + std::to_string(infos[i].stride) + ", type " + std::to_string(infos[i].return_type) + ")";
      return false;
    }
    out->tables[i] = infos[i].binding;
  }
  uint32_t environments = 0, places[2] = {};
  const char* const scene[2] = {"PLESceneInfo_NumProbeBounds", "PLESceneInfo_PLEPositions"};
  if (!reflection.FindConstant(code, size, "$Globals", "NumPrecomputedLightEnvironments", &out->globals,
                               &environments) ||
      !reflection.FindConstants(code, size, "PLESceneInfo", scene, 2, &out->scene_info, places)) {
    *why = "the constants of its bakes are not there";
    return false;
  }
  if (environments != kEnvironmentsAt || places[0] != kCubesAt || places[1] != kPlacesAt) {
    *why = "the constants of its bakes are at +" + std::to_string(environments) + ", +" + std::to_string(places[0]) +
           " and +" + std::to_string(places[1]);
    return false;
  }
  out->known = true;
  return true;
}

ID3D12RootSignature* MakeRoot(ID3D12Device* device, const D3D12_ROOT_PARAMETER1* extra, UINT extra_count,
                              std::string* error) {
  // Unbounded, as the game's own; volatile: the game writes its descriptors as it goes.
  D3D12_DESCRIPTOR_RANGE1 ranges[kTables];
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (uint32_t i = 0; i < kTables; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 UINT_MAX,
                 0,
                 kNames[i].space,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  for (UINT b = 0; b < 3; ++b) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, b));
  params.push_back(compute::RootConstants(0, 99, 2));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  for (UINT i = 0; i < extra_count; ++i) params.push_back(extra[i]);
  D3D12_STATIC_SAMPLER_DESC clamp = {};
  clamp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
  clamp.AddressU = clamp.AddressV = clamp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  clamp.MaxLOD = D3D12_FLOAT32_MAX;
  clamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  return compute::MakeRootSignature(device, params, "the bake's grid's", error, D3D12_ROOT_SIGNATURE_FLAG_NONE, &clamp);
}

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  g_root = MakeRoot(device, nullptr, 0, error);
  if (g_root == nullptr) return false;
  g_fill = compute::MakePipeline(device, g_root, kBakeGridFill, sizeof(kBakeGridFill), "the bake's grid", error);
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

void Bind(ID3D12GraphicsCommandList* list, const Inputs& in) {
  for (uint32_t i = 0; i < kTables; ++i) list->SetComputeRootDescriptorTable(i, in.tables[i]);
  list->SetComputeRootConstantBufferView(kParamGlobals, in.globals);
  list->SetComputeRootConstantBufferView(kParamView, in.view);
  list->SetComputeRootConstantBufferView(kParamSceneInfo, in.scene_info);
  list->SetComputeRootUnorderedAccessView(kParamOut, in.grid);
}

void Record(ID3D12GraphicsCommandList* list, const Inputs& in) {
  if (g_fill == nullptr) return;
  list->SetComputeRootSignature(g_root);
  Bind(list, in);
  const uint32_t constants[2] = {in.frame, in.flags};
  list->SetComputeRoot32BitConstants(kParamConstants, static_cast<UINT>(std::size(constants)), constants, 0);
  list->SetPipelineState(g_fill);
  const uint32_t blocks = kGridLevels * kGridBlocks;
  static_assert(kGridLevels * kGridBlocks <= D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION);
  list->Dispatch((in.flags & kGridWholeGrid) != 0 ? blocks : blocks / kGridTurns, 1, 1);
}

}  // namespace ff7rt::bake_grid
