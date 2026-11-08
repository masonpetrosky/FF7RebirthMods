// SPDX-License-Identifier: MIT

#include "survey.hpp"

#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kSurveyBaseClear.h"
#include "kSurveyBaseCopy.h"
#include "kSurveyBaseDescribe.h"
#include "kSurveyBaseFinish.h"
#include "kSurveyBaseMark.h"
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
#include "kSurveyMeshletClear.h"
#include "kSurveyMeshletCopy.h"
#include "kSurveyMeshletDescribe.h"
#include "kSurveyMeshletFinish.h"
#include "kSurveyMeshletMark.h"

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
  UINT resources = 0;
};

KindPasses g_kinds[kPassKinds];

#define CODE(symbol) Code{symbol, sizeof(symbol)}

int Index(PassKind kind) { return static_cast<int>(kind); }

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
    D3D12_ROOT_PARAMETER1 p = {};
    p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p.DescriptorTable.NumDescriptorRanges = 1;
    p.DescriptorTable.pDescriptorRanges = &ranges[i];
    p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params.push_back(p);
  }
  const auto root_buffer = [&](D3D12_ROOT_PARAMETER_TYPE type, UINT reg, UINT space, D3D12_ROOT_DESCRIPTOR_FLAGS flags) {
    D3D12_ROOT_PARAMETER1 p = {};
    p.ParameterType = type;
    p.Descriptor.ShaderRegister = reg;
    p.Descriptor.RegisterSpace = space;
    p.Descriptor.Flags = flags;
    p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params.push_back(p);
  };
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // the game's $Globals
  if (kind == PassKind::kBase)
    root_buffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // its groups
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // Survey
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE);  // Arena
  root_buffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 99, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE);
  D3D12_ROOT_PARAMETER1 constants = {};
  constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  constants.Constants.ShaderRegister = 0;
  constants.Constants.RegisterSpace = 99;
  constants.Constants.Num32BitValues = 4;
  constants.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params.push_back(constants);

  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
  desc.Desc_1_1.pParameters = params.data();
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string("survey root signature (") + PassName(kind) + "): " +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    compute::Release(message);
    return nullptr;
  }
  ID3D12RootSignature* root = nullptr;
  if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))))
    *error = std::string("CreateRootSignature (survey, ") + PassName(kind) + ") failed";
  blob->Release();
  return root;
}

}  // namespace

uint32_t ArrayCount(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling: return 3;
    case PassKind::kLod: return 2;
    case PassKind::kMeshlet: return 2;
    case PassKind::kBase: return 4;
    default: return 0;
  }
}

uint32_t DwordsPerElement(PassKind kind, uint32_t array) {
  static const uint32_t culling[] = {8, 36, 28, 1}, lod[] = {8, 16, 104}, meshlet[] = {8, 17, 1},
                        base[] = {8, 4, 1, 1, 1};
  if (array > ArrayCount(kind)) return 0;
  switch (kind) {
    case PassKind::kCulling: return culling[array];
    case PassKind::kLod: return lod[array];
    case PassKind::kMeshlet: return meshlet[array];
    case PassKind::kBase: return base[array];
    default: return 0;
  }
}

bool Initialize(ID3D12Device* device, std::string* error) {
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
      {PassKind::kBase, CODE(kSurveyBaseClear), CODE(kSurveyBaseMark), CODE(kSurveyBaseDescribe),
       CODE(kSurveyBaseCopy), CODE(kSurveyBaseFinish)},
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
  return true;
}

bool ready() { return g_kinds[Index(PassKind::kBase)].finish != nullptr; }

void Record(ID3D12GraphicsCommandList* list, const GameBindings& game, const Outputs& out) {
  const KindPasses& k = g_kinds[Index(game.kind)];
  if (k.root == nullptr) return;
  list->SetComputeRootSignature(k.root);
  UINT param = 0;
  for (; param < k.resources; ++param) list->SetComputeRootDescriptorTable(param, game.tables[param]);
  list->SetComputeRootConstantBufferView(param++, game.globals);
  if (game.kind == PassKind::kBase) list->SetComputeRootConstantBufferView(param++, game.groups);
  list->SetComputeRootUnorderedAccessView(param++, out.survey);
  list->SetComputeRootUnorderedAccessView(param++, out.arena);
  // Requests are read only by Copy and Finish, which run only with requests; without them the parameter stays unset
  // (binding the survey or arena buffer there would make it a shader resource and a UAV at once).
  if (out.requests != 0) list->SetComputeRootShaderResourceView(param, out.requests);
  ++param;
  const uint32_t constants[4] = {out.survey_offset, out.requests != 0 ? out.request_count : 0, out.arena_bytes,
                                 out.list_capacity};
  list->SetComputeRoot32BitConstants(param, 4, constants, 0);
  list->SetPipelineState(k.clear);
  list->Dispatch((kRecordBytes / 4 + 63) / 64, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(k.mark);
  list->Dispatch(64, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(k.describe);
  list->Dispatch(kElements, 1, 1);
  compute::UavBarrier(list);
  if (out.requests != 0 && out.request_count != 0) {
    list->SetPipelineState(k.copy);
    list->Dispatch(256, out.request_count * (ArrayCount(game.kind) + 1), 1);
    compute::UavBarrier(list);
    list->SetPipelineState(k.finish);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
  }
}

void WriteRequest(void* destination, uint64_t fingerprint, uint32_t mask, uint32_t status_word,
                  const uint32_t* destinations, const uint32_t* expected_counts) {
  uint32_t words[16] = {static_cast<uint32_t>(fingerprint), static_cast<uint32_t>(fingerprint >> 32), mask,
                        status_word};
  for (int a = 0; a < 5; ++a) {
    words[4 + a] = destinations[a];
    words[10 + a] = expected_counts[a];
  }
  memcpy(destination, words, sizeof(words));
}

bool Parse(const void* bytes, uint32_t request_count, SurveyRecord* record) {
  const auto* w = static_cast<const uint32_t*>(bytes);
  *record = SurveyRecord{};
  if (w[0] < 1 || w[0] > 4) return false;
  record->kind = static_cast<PassKind>(w[0]);
  record->work_count = w[1];
  record->scanned = w[2];
  record->past_elements = w[3];
  record->group_base = w[6];
  record->count_index = w[7];
  const uint64_t mask = uint64_t{w[4]} | uint64_t{w[5]} << 32;
  for (uint32_t e = 0; e < kElements; ++e) {
    ElementInfo& info = record->elements[e];
    info.referenced = (mask >> e & 1) != 0;
    const uint32_t* r = w + (64 + e * 64) / 4;
    info.fingerprint = uint64_t{r[0]} | uint64_t{r[1]} << 32;
    info.count[0] = r[2];
    info.stride[0] = r[3];
    for (uint32_t a = 0; a < 4; ++a) {
      info.count[a + 1] = r[4 + a * 2];
      info.stride[a + 1] = r[5 + a * 2];
    }
    memcpy(info.origin, r + 12, 12);
  }
  for (uint32_t i = 0; i < request_count && i < kMaxRequests; ++i) {
    const uint32_t* r = w + (64 + kElements * 64 + i * 32) / 4;
    record->request_element[i] = r[0];
    record->request_status[i] = r[1];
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
  for (KindPasses& k : g_kinds) {
    for (IUnknown* p : {static_cast<IUnknown*>(k.clear), static_cast<IUnknown*>(k.mark),
                        static_cast<IUnknown*>(k.describe), static_cast<IUnknown*>(k.copy),
                        static_cast<IUnknown*>(k.finish), static_cast<IUnknown*>(k.root)})
      compute::Release(p);
    k = KindPasses{};
  }
}

}  // namespace ff7rt::survey
