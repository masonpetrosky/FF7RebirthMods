// SPDX-License-Identifier: MIT

#include "capture/survey.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include "gpu/compute.hpp"
#include "kSurveyAlbedoClaim.h"
#include "kSurveyAlbedoClear.h"
#include "kSurveyAlbedoCopy.h"
#include "kSurveyAlbedoCopyAlbedo.h"
#include "kSurveyAlbedoDescribe.h"
#include "kSurveyAlbedoFinish.h"
#include "kSurveyAlbedoFinishAlbedo.h"
#include "kSurveyAlbedoMark.h"
#include "kSurveyBaseClear.h"
#include "kSurveyBaseCopy.h"
#include "kSurveyBaseDecode.h"
#include "kSurveyBaseDecodeFinish.h"
#include "kSurveyBaseDescribe.h"
#include "kSurveyBaseFinish.h"
#include "kSurveyBaseIndices.h"
#include "kSurveyBaseInspect.h"
#include "kSurveyBaseMark.h"
#include "kSurveyBaseOwned.h"
#include "kSurveyBasePlace.h"
#include "kSurveyBasePositions.h"
#include "kSurveyBasePublish.h"
#include "kSurveyBaseSize.h"
#include "kSurveyBaseUvs.h"
#include "kSurveyBaseWindMap.h"
#include "kSurveyCullingClear.h"
#include "kSurveyCullingCopy.h"
#include "kSurveyCullingDescribe.h"
#include "kSurveyCullingFinish.h"
#include "kSurveyCullingMark.h"
#include "kSurveyLodClear.h"
#include "kSurveyLodCopy.h"
#include "kSurveyLodDescribe.h"
#include "kSurveyLodFinish.h"
#include "kSurveyLodMark.h"
#include "kSurveyMaskedClaim.h"
#include "kSurveyMaskedClear.h"
#include "kSurveyMaskedCopy.h"
#include "kSurveyMaskedCopyMasks.h"
#include "kSurveyMaskedDescribe.h"
#include "kSurveyMaskedFinish.h"
#include "kSurveyMaskedMark.h"
#include "kSurveyMaskedMasksFinish.h"
#include "kSurveyMeshletClear.h"
#include "kSurveyMeshletCopy.h"
#include "kSurveyMeshletDescribe.h"
#include "kSurveyMeshletFinish.h"
#include "kSurveyMeshletMark.h"
#include "kSurveyShadowMeshClear.h"
#include "kSurveyShadowMeshCopy.h"
#include "kSurveyShadowMeshDecode.h"
#include "kSurveyShadowMeshDecodeFinish.h"
#include "kSurveyShadowMeshDescribe.h"
#include "kSurveyShadowMeshFinish.h"
#include "kSurveyShadowMeshIndices.h"
#include "kSurveyShadowMeshInspect.h"
#include "kSurveyShadowMeshMark.h"
#include "kSurveyShadowMeshOwned.h"
#include "kSurveyShadowMeshPlace.h"
#include "kSurveyShadowMeshPositions.h"
#include "kSurveyShadowMeshPublish.h"
#include "kSurveyShadowMeshSize.h"
#include "kSurveyShadowMeshUvs.h"
#include "kSurveyShadowMeshWindMap.h"

namespace ff7rt::survey {
namespace {

struct Code {
  const void* bytes;
  size_t size;
};

struct KindPasses {
  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState* clear = nullptr;
  ID3D12PipelineState* mark = nullptr;
  ID3D12PipelineState* describe = nullptr;
  ID3D12PipelineState* copy = nullptr;
  ID3D12PipelineState* finish = nullptr;
  ID3D12PipelineState* size = nullptr;  // base pass: the decode through the game's tables
  ID3D12PipelineState* place = nullptr;
  ID3D12PipelineState* decode = nullptr;
  ID3D12PipelineState* split[6] = {};
  ID3D12PipelineState* owned[3] = {};  // gather, publish, finish
  ID3D12PipelineState* decode_finish = nullptr;
  ID3D12PipelineState* claim = nullptr;         // masked prepass: the masks; albedo: the materials
  ID3D12PipelineState* copy_masks = nullptr;    // (albedo: CopyAlbedo)
  ID3D12PipelineState* masks_finish = nullptr;  // (albedo: AlbedoFinish)
  UINT resources = 0;
};

KindPasses g_kinds[kPassKinds];
ID3D12RootSignature* g_owned_root = nullptr;
ID3D12Resource* g_owned_buffer = nullptr;
ID3D12DescriptorHeap* g_owned_heap = nullptr;
bool g_video = false;

// All descriptors are immutable aliases of one committed buffer. No copies from a game heap.
// The target stream has fewer than 2^23 entries, so two normal halves can encode any index.
bool MakeOwnedUvs(ID3D12Device* device, std::string* error) {
  static_assert(kOwnedUvCount <= (1u << 23));
  D3D12_FEATURE_DATA_D3D12_OPTIONS16 opts{};
  g_video = SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &opts, sizeof(opts))) &&
            opts.GPUUploadHeapSupported;
  g_owned_buffer = compute::MakeBuffer(device, g_video ? D3D12_HEAP_TYPE_GPU_UPLOAD : D3D12_HEAP_TYPE_UPLOAD,
                                       kOwnedUvCount * 4, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  if (!g_owned_buffer) return false;
  void* mapped = nullptr;
  const D3D12_RANGE empty{};
  if (FAILED(g_owned_buffer->Map(0, &empty, &mapped))) return false;
  auto* halves = static_cast<uint16_t*>(mapped);
  for (uint32_t i = 0; i < kOwnedUvCount; ++i) {
    halves[2 * i] = static_cast<uint16_t>(0x2000 | (i % 4096));
    halves[2 * i + 1] = static_cast<uint16_t>(0x3000 | (i / 4096));
  }
  g_owned_buffer->Unmap(0, nullptr);
  const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kElements,
                                        D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_owned_heap)))) return false;
  auto handle = g_owned_heap->GetCPUDescriptorHandleForHeapStart();
  const UINT increment = device->GetDescriptorHandleIncrementSize(desc.Type);
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.Format = DXGI_FORMAT_R16G16_FLOAT;
  srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Buffer.NumElements = kOwnedUvCount;
  for (uint32_t i = 0; i < kElements; ++i) {
    device->CreateShaderResourceView(g_owned_buffer, &srv, handle);
    handle.ptr += increment;
  }
  // Do not carry any descriptor table from the previous heap into this dispatch.
  D3D12_DESCRIPTOR_RANGE1 table{
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, UINT_MAX, 0, 100, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE, 0};
  const auto uav = [](UINT i) { return compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, i, 99); };
  g_owned_root = compute::MakeRootSignature(
      device,
      {compute::RootTable(&table), uav(0), uav(1), uav(3), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 99),
       compute::RootConstants(0, 99, 12)},
      "owned UV gather", error);
  return g_owned_root != nullptr;
}

#define CODE(symbol)       \
  Code {                   \
    symbol, sizeof(symbol) \
  }

int Index(PassKind kind) {
  return static_cast<int>(kind);
}

// The kinds that decode (the base pass and the shadow mesh passes) and those with a groups buffer at b2 (the culling
// pass's for the groups' origins).
bool Decodes(PassKind kind) {
  return kind == PassKind::kBase || kind == PassKind::kShadowMesh;
}
bool Batched(PassKind kind) {
  return kind == PassKind::kBase || kind == PassKind::kMasked || kind == PassKind::kAlbedo ||
         kind == PassKind::kShadowMesh || kind == PassKind::kCulling;
}

uint32_t Hash(uint32_t x) {  // game_survey.hlsl's lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

ID3D12RootSignature* MakeRoot(ID3D12Device* device, PassKind kind, std::string* error) {
  size_t count = 0;
  const PassResource* resources = PassResources(kind, &count);
  std::vector<D3D12_DESCRIPTOR_RANGE1> ranges(count);
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (size_t i = 0; i < count; ++i) {
    D3D12_DESCRIPTOR_RANGE1& r = ranges[i];
    r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    r.NumDescriptors = resources[i].array ? UINT_MAX : 1;
    r.BaseShaderRegister = resources[i].reg;
    r.RegisterSpace = resources[i].space;
    r.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
    r.OffsetInDescriptorsFromTableStart = 0;
    params.push_back(compute::RootTable(&ranges[i]));
  }
  const auto root_buffer = [&](D3D12_ROOT_PARAMETER_TYPE type, UINT reg, UINT space,
                               D3D12_ROOT_DESCRIPTOR_FLAGS flags) {
    params.push_back(compute::RootView(type, reg, space, flags));
  };
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // the game's $Globals
  if (Batched(kind))
    root_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // groups
  if (kind == PassKind::kMasked || kind == PassKind::kAlbedo)  // the pixel shader's $Globals
    root_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 3, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // Survey
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // Arena
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // Soup, Masks or Albedo
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // UvSoup (base pass)
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE);
  if (Decodes(kind))  // Copies: the decode requests' cull data (build 3 (7c))
    root_buffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE);
  params.push_back(compute::RootConstants(0, 99, 12));
  return compute::MakeRootSignature(device, params, (std::string("survey, ") + PassName(kind)).c_str(), error);
}

}  // namespace

uint32_t ArrayCount(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling:
      return 3;
    case PassKind::kLod:
      return 2;
    case PassKind::kMeshlet:
      return 2;
    case PassKind::kBase:
      return 4;
    case PassKind::kShadowMesh:
      return 4;
    case PassKind::kMasked:
      return 0;
    case PassKind::kAlbedo:
      return 0;
    default:
      return 0;
  }
}

uint32_t DwordsPerElement(PassKind kind, uint32_t array) {
  static const uint32_t culling[] = {8, 36, 28, 1}, lod[] = {8, 16, 104}, meshlet[] = {8, 17, 1},
                        base[] = {8, 4, 1, 1, 1}, masked[] = {8};
  if (array > ArrayCount(kind)) return 0;
  switch (kind) {
    case PassKind::kCulling:
      return culling[array];
    case PassKind::kLod:
      return lod[array];
    case PassKind::kMeshlet:
      return meshlet[array];
    case PassKind::kBase:
      return base[array];
    case PassKind::kShadowMesh:
      return base[array];
    case PassKind::kMasked:
      return masked[array];
    case PassKind::kAlbedo:
      return masked[array];  // the control points alone, as the masked prepass
    default:
      return 0;
  }
}

bool OwnedUvsInVideoMemory() {
  return g_video;
}

bool Initialize(ID3D12Device* device, std::string* error, bool owned_uv, bool wind_map) {
  if (owned_uv && !MakeOwnedUvs(device, error)) {
    if (error->empty()) *error = "Could not allocate the private UV control buffer or heap";
    return false;
  }
  struct Set {
    PassKind kind;
    Code clear, mark, describe, copy, finish;
  };
  const Set sets[] = {
      {PassKind::kCulling, CODE(kSurveyCullingClear), CODE(kSurveyCullingMark), CODE(kSurveyCullingDescribe),
       CODE(kSurveyCullingCopy), CODE(kSurveyCullingFinish)},
      {PassKind::kLod, CODE(kSurveyLodClear), CODE(kSurveyLodMark), CODE(kSurveyLodDescribe), CODE(kSurveyLodCopy),
       CODE(kSurveyLodFinish)},
      {PassKind::kMeshlet, CODE(kSurveyMeshletClear), CODE(kSurveyMeshletMark), CODE(kSurveyMeshletDescribe),
       CODE(kSurveyMeshletCopy), CODE(kSurveyMeshletFinish)},
      {PassKind::kBase, CODE(kSurveyBaseClear), CODE(kSurveyBaseMark), CODE(kSurveyBaseDescribe), CODE(kSurveyBaseCopy),
       CODE(kSurveyBaseFinish)},
      {PassKind::kMasked, CODE(kSurveyMaskedClear), CODE(kSurveyMaskedMark), CODE(kSurveyMaskedDescribe),
       CODE(kSurveyMaskedCopy), CODE(kSurveyMaskedFinish)},
      {PassKind::kAlbedo, CODE(kSurveyAlbedoClear), CODE(kSurveyAlbedoMark), CODE(kSurveyAlbedoDescribe),
       CODE(kSurveyAlbedoCopy), CODE(kSurveyAlbedoFinish)},
      {PassKind::kShadowMesh, CODE(kSurveyShadowMeshClear), CODE(kSurveyShadowMeshMark),
       CODE(kSurveyShadowMeshDescribe), CODE(kSurveyShadowMeshCopy), CODE(kSurveyShadowMeshFinish)},
  };
  for (const Set& s : sets) {
    KindPasses& k = g_kinds[Index(s.kind)];
    size_t count = 0;
    PassResources(s.kind, &count);
    k.resources = static_cast<UINT>(count);
    k.root = MakeRoot(device, s.kind, error);
    if (k.root == nullptr) return false;
    k.clear = compute::MakePipeline(device, k.root, s.clear.bytes, s.clear.size, "survey clear", error);
    k.mark = compute::MakePipeline(device, k.root, s.mark.bytes, s.mark.size, "survey mark", error);
    k.describe = compute::MakePipeline(device, k.root, s.describe.bytes, s.describe.size, "survey describe", error);
    k.copy = compute::MakePipeline(device, k.root, s.copy.bytes, s.copy.size, "survey copy", error);
    k.finish = compute::MakePipeline(device, k.root, s.finish.bytes, s.finish.size, "survey finish", error);
    if (k.clear == nullptr || k.mark == nullptr || k.describe == nullptr || k.copy == nullptr || k.finish == nullptr)
      return false;
  }
  KindPasses& base = g_kinds[Index(PassKind::kBase)];
  base.size = compute::MakePipeline(device, base.root, kSurveyBaseSize, sizeof(kSurveyBaseSize), "size", error);
  base.place = compute::MakePipeline(device, base.root, kSurveyBasePlace, sizeof(kSurveyBasePlace), "place", error);
  base.decode = compute::MakePipeline(device, base.root, kSurveyBaseDecode, sizeof(kSurveyBaseDecode), "decode", error);
  base.decode_finish = compute::MakePipeline(device, base.root, kSurveyBaseDecodeFinish,
                                             sizeof(kSurveyBaseDecodeFinish), "decode finish", error);
  KindPasses& shadow = g_kinds[Index(PassKind::kShadowMesh)];
  shadow.size = compute::MakePipeline(device, shadow.root, kSurveyShadowMeshSize, sizeof(kSurveyShadowMeshSize),
                                      "shadow mesh size", error);
  shadow.place = compute::MakePipeline(device, shadow.root, kSurveyShadowMeshPlace, sizeof(kSurveyShadowMeshPlace),
                                       "shadow mesh place", error);
  shadow.decode = compute::MakePipeline(device, shadow.root, kSurveyShadowMeshDecode, sizeof(kSurveyShadowMeshDecode),
                                        "shadow mesh decode", error);
  shadow.decode_finish =
      compute::MakePipeline(device, shadow.root, kSurveyShadowMeshDecodeFinish, sizeof(kSurveyShadowMeshDecodeFinish),
                            "shadow mesh decode finish", error);
  const Code steps[2][7] = {
      {CODE(kSurveyBaseIndices), CODE(kSurveyBasePositions), CODE(kSurveyBaseUvs), CODE(kSurveyBasePublish),
       CODE(kSurveyBaseInspect), CODE(kSurveyBaseOwned), CODE(kSurveyBaseDecodeFinish)},
      {CODE(kSurveyShadowMeshIndices), CODE(kSurveyShadowMeshPositions), CODE(kSurveyShadowMeshUvs),
       CODE(kSurveyShadowMeshPublish), CODE(kSurveyShadowMeshInspect), CODE(kSurveyShadowMeshOwned),
       CODE(kSurveyShadowMeshDecodeFinish)}};
  const char* names[] = {"decode indices",        "decode positions", "decode UVs",     "publish UVs",
                         "inspect vertex ranges", "owned UV control", "owned UV finish"};
  for (int variant = 0; variant < 2; ++variant) {
    KindPasses& k = variant == 0 ? base : shadow;
    if (wind_map) {
      const Code maps[] = {CODE(kSurveyBaseWindMap), CODE(kSurveyShadowMeshWindMap)};
      const auto& code = maps[variant];
      k.split[5] = compute::MakePipeline(device, k.root, code.bytes, code.size, "wind corner map", error);
      if (!k.split[5]) return false;
    }
    for (int i = 0; i < 5; ++i) {
      const Code& code = steps[variant][i];
      k.split[i] = compute::MakePipeline(device, k.root, code.bytes, code.size, names[i], error);
      if (k.split[i] == nullptr) return false;
    }
    if (owned_uv) {
      int pass = 0;
      for (int i : {5, 3, 6}) {
        const Code& code = steps[variant][i];
        auto* pipeline = compute::MakePipeline(device, g_owned_root, code.bytes, code.size, names[i], error);
        if (!pipeline) return false;
        k.owned[pass++] = pipeline;
      }
    }
  }
  KindPasses& masked = g_kinds[Index(PassKind::kMasked)];
  masked.claim =
      compute::MakePipeline(device, masked.root, kSurveyMaskedClaim, sizeof(kSurveyMaskedClaim), "claim masks", error);
  masked.copy_masks = compute::MakePipeline(device, masked.root, kSurveyMaskedCopyMasks, sizeof(kSurveyMaskedCopyMasks),
                                            "copy masks", error);
  masked.masks_finish = compute::MakePipeline(device, masked.root, kSurveyMaskedMasksFinish,
                                              sizeof(kSurveyMaskedMasksFinish), "masks finish", error);
  KindPasses& albedo = g_kinds[Index(PassKind::kAlbedo)];
  albedo.claim =
      compute::MakePipeline(device, albedo.root, kSurveyAlbedoClaim, sizeof(kSurveyAlbedoClaim), "claim albedo", error);
  albedo.copy_masks = compute::MakePipeline(device, albedo.root, kSurveyAlbedoCopyAlbedo,
                                            sizeof(kSurveyAlbedoCopyAlbedo), "copy albedo", error);
  albedo.masks_finish = compute::MakePipeline(device, albedo.root, kSurveyAlbedoFinishAlbedo,
                                              sizeof(kSurveyAlbedoFinishAlbedo), "albedo finish", error);
  return base.size != nullptr && base.place != nullptr && base.decode != nullptr && base.decode_finish != nullptr &&
         shadow.size != nullptr && shadow.place != nullptr && shadow.decode != nullptr &&
         shadow.decode_finish != nullptr && masked.claim != nullptr && masked.copy_masks != nullptr &&
         masked.masks_finish != nullptr && albedo.claim != nullptr && albedo.copy_masks != nullptr &&
         albedo.masks_finish != nullptr;
}

bool ready() {
  return g_kinds[Index(PassKind::kBase)].finish != nullptr;
}

void Record(ID3D12GraphicsCommandList* list, const GameBindings& game, const Outputs& out) {
  const KindPasses& k = g_kinds[Index(game.kind)];
  if (k.root == nullptr || (out.owned_uv && !g_owned_heap)) return;
  list->SetComputeRootSignature(k.root);
  UINT param = 0;
  for (; param < k.resources; ++param) list->SetComputeRootDescriptorTable(param, game.tables[param]);
  list->SetComputeRootConstantBufferView(param++, game.globals);
  if (Batched(game.kind)) list->SetComputeRootConstantBufferView(param++, game.groups);
  if (game.kind == PassKind::kMasked || game.kind == PassKind::kAlbedo)
    list->SetComputeRootConstantBufferView(param++, game.pixel_globals);
  list->SetComputeRootUnorderedAccessView(param++, out.survey);
  list->SetComputeRootUnorderedAccessView(param++, out.arena);
  // The soup is written only by the base pass decode, and requests are read only by the passes that run with
  // requests; otherwise these parameters stay unset (binding the survey or arena buffer there instead would make one
  // buffer a shader resource and a UAV at once).
  if (out.soup != 0) list->SetComputeRootUnorderedAccessView(param, out.soup);
  else if (game.kind == PassKind::kMasked && out.masks != 0) list->SetComputeRootUnorderedAccessView(param, out.masks);
  else if (game.kind == PassKind::kAlbedo && out.albedo != 0)
    list->SetComputeRootUnorderedAccessView(param, out.albedo);
  ++param;
  if (out.soup != 0 && out.soup_uv != 0) list->SetComputeRootUnorderedAccessView(param, out.soup_uv);
  ++param;
  if (out.requests != 0) list->SetComputeRootShaderResourceView(param, out.requests);
  ++param;
  const bool copies = Decodes(game.kind) && out.soup != 0 && out.copies != 0;
  if (Decodes(game.kind)) {
    if (copies) list->SetComputeRootShaderResourceView(param, out.copies);
    ++param;
  }
  const uint32_t request_count = out.requests != 0 ? out.request_count : 0;
  const uint32_t constants[12] = {out.survey_offset,
                                  request_count,
                                  out.arena_bytes,
                                  out.list_capacity,
                                  out.soup != 0 ? out.soup_triangles : 0,
                                  copies ? out.copies_bytes : 0,
                                  game.uv_sets,
                                  0,
                                  0,
                                  out.residency_offset,
                                  out.residency_bytes,
                                  out.requests ? out.watch_count : 0};
  list->SetComputeRoot32BitConstants(param, 12, constants, 0);
  list->SetPipelineState(k.clear);
  list->Dispatch((kRecordBytes / 4 + 63) / 64, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(k.mark);
  list->SetComputeRoot32BitConstant(param, game.held, 7);
  list->Dispatch(64, 1, 1);
  list->SetComputeRoot32BitConstant(param, 0, 7);
  compute::UavBarrier(list);
  list->SetPipelineState(k.describe);
  list->Dispatch(kElements, 1, 1);
  compute::UavBarrier(list);
  if (game.kind == PassKind::kMasked || game.kind == PassKind::kAlbedo) {
    // Mask or albedo requests: claims from the batch, the copies, the requests' outcome.
    const bool masked = game.kind == PassKind::kMasked;
    if (request_count == 0 || (masked ? out.masks : out.albedo) == 0) return;
    list->SetPipelineState(k.claim);
    list->Dispatch(64, 1, 1);
    compute::UavBarrier(list);
    list->SetPipelineState(k.copy_masks);
    list->Dispatch(masked ? kMaskClaims : kAlbedoClaims, request_count, 1);
    compute::UavBarrier(list);
    list->SetPipelineState(k.masks_finish);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
    return;
  }
  if (Decodes(game.kind) && out.soup != 0) {  // decode requests (without a soup: copy requests, below)
    if (request_count == 0) return;
    auto* finish = k.decode_finish;
    if (out.max_meshes != 0) {  // size requests
      list->SetPipelineState(k.size);
      list->Dispatch((out.max_meshes + 63) / 64, request_count, 1);
    }
    // A full Chapter 12 batch had 31 Sizes and one Decode. Only launch that Decode's grid. Place resolves
    // the element once per request. Separate decodes write disjoint soups, bases and counters.
    if (std::any_of(out.decode_entries, out.decode_entries + request_count, [](uint32_t n) { return n != 0; })) {
      list->SetPipelineState(k.place);
      list->Dispatch(request_count, 1, 1);
      // check_place.py reads the order of these grids and barriers from DRED.
      const bool split = out.split_decode || out.inspect_views || out.owned_uv;
      for (int step = 0; step < (split ? 2 : 1); ++step) {
        compute::UavBarrier(list);
        list->SetPipelineState(split ? k.split[step] : k.decode);
        for (uint32_t i = 0; i < request_count; ++i) {
          if (out.decode_entries[i] == 0) continue;
          const DecodeGrid grid = GridFor(out.decode_entries[i]);
          const uint32_t dispatch[] = {i, grid.x};
          list->SetComputeRoot32BitConstants(param, 2, dispatch, 7);
          list->Dispatch(grid.x, grid.y, 1);
        }
      }
      if (split) {
        if (k.split[5] && !out.inspect_views && !out.owned_uv) {
          for (uint32_t i = 0; i < request_count; ++i) {
            if (!out.wind_map[i] || !out.decode_entries[i]) continue;
            compute::UavBarrier(list);
            list->SetPipelineState(k.split[5]);
            list->SetComputeRoot32BitConstant(param, i, 7);
            list->Dispatch((59935 + 63) / 64, 1, 1);
          }
        }
        // Preserve the GPU verdict before any texture load. The normal final readback supersedes it.
        if (out.checkpoint_source && out.checkpoint_target) {
          compute::Transition(list, out.checkpoint_source, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_COPY_SOURCE);
          list->CopyBufferRegion(out.checkpoint_target, out.survey_offset, out.checkpoint_source, out.survey_offset,
                                 kRecordBytes);
          compute::Transition(list, out.checkpoint_source, D3D12_RESOURCE_STATE_COPY_SOURCE,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        auto* gather = k.split[out.inspect_views ? 4 : 2];
        auto* publish = k.split[3];
        if (out.owned_uv) {
          // This signature has no game bindings. At close the next survey rebinds its heap.
          list->SetDescriptorHeaps(1, &g_owned_heap);
          list->SetComputeRootSignature(g_owned_root);
          list->SetComputeRootDescriptorTable(0, g_owned_heap->GetGPUDescriptorHandleForHeapStart());
          list->SetComputeRootUnorderedAccessView(1, out.survey);
          list->SetComputeRootUnorderedAccessView(2, out.arena);
          list->SetComputeRootUnorderedAccessView(3, out.soup_uv);
          list->SetComputeRootShaderResourceView(4, out.requests);
          param = 5;
          list->SetComputeRoot32BitConstants(param, 12, constants, 0);
          gather = k.owned[0];
          publish = k.owned[1];
          finish = k.owned[2];
        }
        for (uint32_t i = 0; i < request_count; ++i) {
          if (!out.decode_entries[i]) continue;
          list->SetComputeRoot32BitConstant(param, out.uv_stage[i], 11);
          for (uint32_t first = 0; first < out.decode_triangles[i]; first += kUvTile) {
            const uint32_t dispatch[] = {i, first};
            list->SetComputeRoot32BitConstants(param, 2, dispatch, 7);
            const uint32_t count = std::min(kUvTile, out.decode_triangles[i] - first);
            for (auto* step : {gather, publish}) {
              compute::UavBarrier(list);
              list->SetPipelineState(step);
              list->Dispatch((count + 63) / 64, 1, 1);
            }
          }
        }
      }
    }
    compute::UavBarrier(list);
    list->SetPipelineState(finish);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
    return;
  }
  if (out.requests != 0 && out.request_count != 0) {
    list->SetPipelineState(k.copy);
    list->Dispatch(256, out.request_count * (ArrayCount(game.kind) + 1), 1);
    compute::UavBarrier(list);
    list->SetPipelineState(k.finish);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
  }
}

void AddDecodeRequest(void* requests, Outputs& out, const DecodeRequest& r) {
  const uint32_t index = out.request_count++;
  if (r.mode == 1) out.max_meshes = std::max(out.max_meshes, r.mesh_count);
  else {
    out.decode_entries[index] = r.entry_count;
    out.decode_triangles[index] = r.soup_triangles;
    out.uv_stage[index] = r.uv_stage;
    out.wind_map[index] = r.wind_map != 0;
    if (r.wind_map) out.split_decode = true;
  }
  auto* destination = static_cast<uint8_t*>(requests) + index * kRequestBytes;
  const uint32_t words[16] = {static_cast<uint32_t>(r.fingerprint),
                              static_cast<uint32_t>(r.fingerprint >> 32),
                              r.mode,
                              r.status_word,
                              r.runs,
                              r.entries,
                              r.mesh_triangles,
                              r.entry_offsets,
                              r.mesh_base,
                              r.wind_map,
                              r.soup_triangles,
                              r.mesh_count,
                              r.entry_count,
                              r.cull_data,
                              r.cull_count,
                              r.ticket};
  memcpy(destination, words, sizeof(words));
  memcpy(static_cast<uint8_t*>(requests) + kSoupMapsOffset + index * sizeof(SoupMap), &r.soup, sizeof(SoupMap));
}

void WriteMaskRequest(void* destination, const MaskRequest& r) {
  const uint32_t words[16] = {static_cast<uint32_t>(r.fingerprint),
                              static_cast<uint32_t>(r.fingerprint >> 32),
                              3,
                              r.status_word,
                              r.table,
                              r.list,
                              r.first_slot,
                              r.slots,
                              r.capacity,
                              r.foliage ? 1u : 0u,
                              0,
                              0,
                              0,
                              0,
                              0,
                              r.ticket};
  memcpy(destination, words, sizeof(words));
}

void WriteAlbedoRequest(void* destination, const AlbedoRequest& r) {
  const uint32_t words[16] = {static_cast<uint32_t>(r.fingerprint),
                              static_cast<uint32_t>(r.fingerprint >> 32),
                              4,
                              r.status_word,
                              r.table,
                              r.list,
                              r.first_tile,
                              r.tiles,
                              r.capacity,
                              0,
                              0,
                              0,
                              0,
                              0,
                              0,
                              r.ticket};
  memcpy(destination, words, sizeof(words));
}

void WriteRequest(void* destination, uint64_t fingerprint, uint32_t mask, uint32_t status_word, uint32_t ticket,
                  const uint32_t* destinations, const uint32_t* expected_counts) {
  uint32_t words[16] = {static_cast<uint32_t>(fingerprint), static_cast<uint32_t>(fingerprint >> 32), mask,
                        status_word};
  for (int a = 0; a < 5; ++a) {
    words[4 + a] = destinations[a];
    words[10 + a] = expected_counts[a];
  }
  words[15] = ticket;
  memcpy(destination, words, sizeof(words));
}

bool Parse(const void* bytes, uint32_t request_count, SurveyRecord* record) {
  const auto* w = static_cast<const uint32_t*>(bytes);
  *record = SurveyRecord{};
  if (w[0] < 1 || w[0] >= static_cast<uint32_t>(kPassKinds)) return false;
  record->kind = static_cast<PassKind>(w[0]);
  record->work_count = w[1];
  record->scanned = w[2];
  record->past_elements = w[3];
  record->group_base = w[6];
  record->count_index = w[7];
  if (record->kind == PassKind::kBase) memcpy(record->wind, w + 12, sizeof(record->wind));
  if (record->kind == PassKind::kCulling) {
    float least, scale;
    memcpy(&least, w + 8, 4);
    memcpy(&scale, w + 9, 4);
    if (scale > 0 && scale < 1e6f) record->lod_scale = scale;
    if (least > 1e-9f && least < 1e-1f) record->least_size = least;  // (else other constants stand there)
  }
  const uint64_t mask = uint64_t{w[4]} | uint64_t{w[5]} << 32, drawn = uint64_t{w[10]} | uint64_t{w[11]} << 32;
  for (uint32_t e = 0; e < kElements; ++e) {
    ElementInfo& info = record->elements[e];
    info.held = (mask >> e & 1) != 0;
    info.referenced = (drawn >> e & 1) != 0;
    const uint32_t* r = w + (64 + e * 64) / 4;
    info.fingerprint = uint64_t{r[0]} | uint64_t{r[1]} << 32;
    info.count[0] = r[2];
    info.stride[0] = r[3];
    for (uint32_t a = 0; a < 4; ++a) {
      info.count[a + 1] = r[4 + a * 2];
      info.stride[a + 1] = r[5 + a * 2];
    }
    if (record->kind == PassKind::kCulling) {
      info.mips_hash = uint64_t{r[10]} | uint64_t{r[11]} << 32;
      info.watched = (r[15] >> 31) != 0;
      info.lost = r[15] & 0x7FFFFFFFu;
    }
    if (record->kind == PassKind::kMasked) info.first_mask_slot = r[4];
    memcpy(info.origin, r + 12, 12);
  }
  for (uint32_t i = 0; i < request_count && i < kMaxRequests; ++i) {
    const uint32_t* r = w + (64 + kElements * 64 + i * 32) / 4;
    record->request_element[i] = r[0];
    record->request_status[i] = r[1];
    memcpy(&record->vertices[i], w + kRangesAt / 4 + i * (sizeof(VertexRange) / 4), sizeof(VertexRange));
    memcpy(record->request_counters[i], r + 2, sizeof(record->request_counters[i]));
  }
  return true;
}

uint64_t Fingerprint(const void* control_points, uint32_t count, uint32_t stride) {
  uint32_t sum = 0, x = 0;
  for (uint32_t t = 0; t < count && t < 64; ++t) {
    uint32_t words[8];
    memcpy(words, static_cast<const uint8_t*>(control_points) + size_t{t} * stride, 32);
    uint32_t h = Hash(t * 0x9E3779B9u + 1);
    for (uint32_t k = 0; k < 8; ++k) h = Hash(h ^ words[k]);
    sum += h;
    x ^= Hash(h + 0x632BE5ABu);
  }
  return uint64_t{Hash(sum ^ Hash(count))} | uint64_t{Hash(x ^ Hash(stride + 0x85EBCA6Bu))} << 32;
}

void Shutdown() {
  compute::Release(g_owned_root);
  g_owned_root = nullptr;
  compute::Release(g_owned_heap);
  compute::Release(g_owned_buffer);
  g_owned_heap = nullptr;
  g_owned_buffer = nullptr;
  g_video = false;
  for (KindPasses& k : g_kinds) {
    for (auto* p : k.owned) compute::Release(p);
    for (auto* p : k.split) compute::Release(p);
    for (IUnknown* p :
         {static_cast<IUnknown*>(k.clear), static_cast<IUnknown*>(k.mark), static_cast<IUnknown*>(k.describe),
          static_cast<IUnknown*>(k.copy), static_cast<IUnknown*>(k.finish), static_cast<IUnknown*>(k.size),
          static_cast<IUnknown*>(k.place), static_cast<IUnknown*>(k.decode), static_cast<IUnknown*>(k.decode_finish),
          static_cast<IUnknown*>(k.claim), static_cast<IUnknown*>(k.copy_masks), static_cast<IUnknown*>(k.masks_finish),
          static_cast<IUnknown*>(k.root)})
      compute::Release(p);
    k = KindPasses{};
  }
}

}  // namespace ff7rt::survey
