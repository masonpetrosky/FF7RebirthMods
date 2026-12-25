// SPDX-License-Identifier: MIT

#include "bake_grid.hpp"

#include <iterator>
#include <vector>

#include "compute.hpp"
#include "kBakeGridFill.h"
#include "kBakeShownVote.h"

namespace ff7rt::bake_grid {
namespace {

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_fill = nullptr;
ID3D12RootSignature* g_vote_root = nullptr;
ID3D12PipelineState* g_vote = nullptr;
constexpr UINT kVoteTextures = 4;  // the depth and G-buffers A, B and D (t0 to t3), behind MakeRoot's parameters

// The game's tables, in the order of the parameters: the name its shaders give each, the space it has in
// bake_grid.hlsl, and what a resource in it is (D3D12_SHADER_INPUT_BIND_DESC's: a structure's size; else a typed
// buffer's return type; else the dimension).
struct Table {
  const char* name;
  uint32_t space, stride, typed, dimension;
};
constexpr uint32_t kReturnsUint = 4, kReturnsFloat = 5, kBuffer = 1, kCube = 9, kCubeArray = 10;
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
// The composite does not read the probes' light. It has the pictures.
constexpr uint32_t kLightTable = 1;
constexpr Table kPictures = {"ReflectionCubemaps", 1, 0, 0, kCube};
const Table& TableOf(Reader reader, uint32_t i) {
  return reader == Reader::kComposite && i == kLightTable ? kPictures : kNames[i];
}

}  // namespace

bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Reader reader, Bindings* out,
              std::string* why) {
  const char* names[kTables];
  for (uint32_t i = 0; i < kTables; ++i) names[i] = TableOf(reader, i).name;
  ff7r::ResourceInfo infos[kTables];
  if (!reflection.DescribeResources(code, size, names, kTables, infos)) {
    *why = "one of its bakes' tables is not there";
    return false;
  }
  for (uint32_t i = 0; i < kTables; ++i) {
    const Table& t = TableOf(reader, i);
    if (infos[i].dimension != t.dimension || (t.stride != 0 && infos[i].stride != t.stride) ||
        (t.typed != 0 && infos[i].return_type != t.typed)) {
      *why = std::string(t.name) + " is not as we know it (dimension " + std::to_string(infos[i].dimension) +
             ", stride " + std::to_string(infos[i].stride) + ", type " + std::to_string(infos[i].return_type) + ")";
      return false;
    }
    out->tables[i] = infos[i].binding;
  }
  // Where bake_grid.hlsl has the constants: PLESceneInfo's, the last two of them the pictures', and the count.
  constexpr const char* kScene[] = {"PLESceneInfo_NumProbeBounds", "PLESceneInfo_PLEPositions",
                                    "PLESceneInfo_ReflectionOffsets", "PLESceneInfo_ReflectionProperties"};
  constexpr uint32_t kSceneAt[] = {kCubesAt, kPlacesAt, 0, 8192};
  const uint32_t count = reader == Reader::kComposite ? 4 : 2;
  uint32_t environments = 0, at[4] = {};
  if (!reflection.FindConstant(code, size, "$Globals", "NumPrecomputedLightEnvironments", &out->globals,
                               &environments) ||
      !reflection.FindConstants(code, size, "PLESceneInfo", kScene, count, &out->scene_info, at)) {
    *why = "the constants of its bakes are not there";
    return false;
  }
  bool known = environments == (reader == Reader::kComposite ? 160 : kEnvironmentsAt);
  for (uint32_t i = 0; i < count; ++i) known = known && at[i] == kSceneAt[i];
  if (!known) {
    *why = "the constants of its bakes are at +" + std::to_string(environments);
    for (uint32_t i = 0; i < count; ++i) *why += ", +" + std::to_string(at[i]);
    return false;
  }
  out->known = true;
  return true;
}

ID3D12RootSignature* MakeRoot(ID3D12Device* device, Reader reader, const D3D12_ROOT_PARAMETER1* extra, UINT extra_count,
                              std::string* error) {
  // Unbounded, as the game's own; volatile: the game writes its descriptors as it goes.
  D3D12_DESCRIPTOR_RANGE1 ranges[kTables];
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (uint32_t i = 0; i < kTables; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 UINT_MAX,
                 0,
                 TableOf(reader, i).space,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    params.push_back(compute::RootTable(&ranges[i]));
  }
  for (UINT b = 0; b < 3; ++b) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, b));
  params.push_back(compute::RootConstants(0, 99, kConstants));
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
  g_root = MakeRoot(device, Reader::kSampleGi, nullptr, 0, error);
  if (g_root == nullptr) return false;
  g_fill = compute::MakePipeline(device, g_root, kBakeGridFill, sizeof(kBakeGridFill), "the bake's grid", error);
  if (g_fill == nullptr) return false;
  D3D12_DESCRIPTOR_RANGE1 ranges[kVoteTextures];
  D3D12_ROOT_PARAMETER1 textures[kVoteTextures];
  for (UINT i = 0; i < kVoteTextures; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    textures[i] = compute::RootTable(&ranges[i]);
  }
  g_vote_root = MakeRoot(device, Reader::kComposite, textures, kVoteTextures, error);
  if (g_vote_root == nullptr) return false;
  g_vote = compute::MakePipeline(device, g_vote_root, kBakeShownVote, sizeof(kBakeShownVote), "the sky's votes", error);
  return g_vote != nullptr;
}

void Shutdown() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_fill), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_vote),
                      static_cast<IUnknown*>(g_vote_root)})
    compute::Release(p);
  g_fill = g_vote = nullptr;
  g_root = g_vote_root = nullptr;
}

bool ready() {
  return g_fill != nullptr && g_vote != nullptr;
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

void RecordVotes(ID3D12GraphicsCommandList* list, const VoteInputs& in) {
  if (g_vote == nullptr || in.across == 0 || in.down == 0) return;
  list->SetComputeRootSignature(g_vote_root);
  Bind(list, in.bakes);
  const D3D12_GPU_DESCRIPTOR_HANDLE textures[kVoteTextures] = {in.depth, in.gbuffer_a, in.gbuffer_b, in.gbuffer_d};
  for (UINT i = 0; i < kVoteTextures; ++i) list->SetComputeRootDescriptorTable(kParams + i, textures[i]);
  const uint32_t constants[2] = {in.across, in.down};
  list->SetComputeRoot32BitConstants(kParamConstants, static_cast<UINT>(std::size(constants)), constants, 0);
  list->SetPipelineState(g_vote);
  list->Dispatch((in.across + 7) / 8, (in.down + 7) / 8, 1);  // bake_grid.hlsl's [numthreads(8, 8, 1)]
}

}  // namespace ff7rt::bake_grid
