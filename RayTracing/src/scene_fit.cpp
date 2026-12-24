// SPDX-License-Identifier: MIT

#include "scene_fit.hpp"

#include <atomic>
#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kBodyMarks.h"
#include "kSceneFit.h"

namespace ff7rt::scene_fit {
namespace {

constexpr uint32_t kBytes = kWords * 4;
constexpr uint32_t kReadbackSlots = 8;  // the log reads the oldest: done on the GPU by then
constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pipeline = nullptr;
ID3D12RootSignature* g_marks_root = nullptr;
ID3D12PipelineState* g_marks_pipeline = nullptr;
ID3D12Resource* g_buffer = nullptr;
ID3D12Resource* g_readback = nullptr;
ID3D12Resource* g_predicate = nullptr;  // the verdict's copy (its first word; the second stays 0), at rest in COMMON
ID3D12Resource* g_prev_predicate = nullptr;  // verdict prior to latest Record() (what AtLightingDraw predicated on)
const uint8_t* g_mapped = nullptr;
std::atomic<uint64_t> g_records{0};

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // scene_fit.hlsl: t0 a one-descriptor table (the game's scene depth), t1-t4 the TLAS, records, UV soup and masks as
  // root views, b1 the game's View, b0 space99 the alpha limits and build 61's three words, u0 the verdict.
  static const D3D12_DESCRIPTOR_RANGE1 depth = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0};
  std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootTable(&depth)};
  for (UINT t = 1; t <= 4; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 99, 6));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  g_root = compute::MakeRootSignature(device, params, "the scene's fit", error);
  if (g_root == nullptr) return false;
  g_pipeline = compute::MakePipeline(device, g_root, kSceneFit, sizeof(kSceneFit), "the scene's fit", error);
  if (g_pipeline == nullptr) return false;
  // body_marks.hlsl: t0 and t1 one-descriptor tables (the game's scene depth and G-buffer B), b1 its View, u0 the
  // buffer.
  static const D3D12_DESCRIPTOR_RANGE1 gbuffer_b = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0};
  g_marks_root = compute::MakeRootSignature(
      device,
      {compute::RootTable(&depth), compute::RootTable(&gbuffer_b), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0)},
      "the body marks", error);
  if (g_marks_root == nullptr) return false;
  g_marks_pipeline =
      compute::MakePipeline(device, g_marks_root, kBodyMarks, sizeof(kBodyMarks), "the body marks", error);
  if (g_marks_pipeline == nullptr) return false;
  g_buffer = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, BufferBytes(kMostWidth, kMostHeight),
                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kBytes} * kReadbackSlots,
                                   D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  g_predicate = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, 8, D3D12_RESOURCE_FLAG_NONE,
                                    D3D12_RESOURCE_STATE_COMMON);  // zeroed when made: fits until judged
  g_prev_predicate =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, 8, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
  void* mapped = nullptr;
  if (g_buffer == nullptr || g_readback == nullptr || g_predicate == nullptr || g_prev_predicate == nullptr ||
      FAILED(g_readback->Map(0, nullptr, &mapped)) || mapped == nullptr) {
    *error = "the scene's fit's buffers were not made";
    return false;
  }
  g_mapped = static_cast<const uint8_t*>(mapped);
  g_records = 0;
  g_buffer->SetName(L"FF7RT scene fit");
  g_readback->SetName(L"FF7RT scene fit readback");
  g_predicate->SetName(L"FF7RT scene fit predicate");
  g_prev_predicate->SetName(L"FF7RT scene fit prev predicate");
  return true;
}

void Shutdown() {
  if (g_readback != nullptr && g_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_readback->Unmap(0, &none);
  }
  g_mapped = nullptr;
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_pipeline), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_marks_pipeline),
        static_cast<IUnknown*>(g_marks_root), static_cast<IUnknown*>(g_buffer), static_cast<IUnknown*>(g_readback),
        static_cast<IUnknown*>(g_predicate), static_cast<IUnknown*>(g_prev_predicate)})
    compute::Release(p);
  g_pipeline = g_marks_pipeline = nullptr;
  g_root = g_marks_root = nullptr;
  g_buffer = g_readback = g_predicate = g_prev_predicate = nullptr;
}

bool ready() {
  return g_pipeline != nullptr && g_buffer != nullptr && g_mapped != nullptr;
}

D3D12_GPU_VIRTUAL_ADDRESS Address() {
  return g_buffer != nullptr ? g_buffer->GetGPUVirtualAddress() : 0;
}
ID3D12Resource* Buffer() {
  return g_buffer;
}

void Record(ID3D12GraphicsCommandList* list, const Inputs& in) {
  if (!ready() || in.depth.ptr == 0 || in.view == 0 || in.tlas == 0) return;
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(0, in.depth);
  const D3D12_GPU_VIRTUAL_ADDRESS views[4] = {in.tlas, in.records, in.uv_soup, in.masks};
  for (UINT i = 0; i < 4; ++i) list->SetComputeRootShaderResourceView(1 + i, views[i]);
  list->SetComputeRootConstantBufferView(5, in.view);
  const uint32_t constants[6] = {in.alpha_limits[0],       in.alpha_limits[1], in.alpha_limits[2],
                                 in.environment_instances, in.scene_serial,    in.frame};
  list->SetComputeRoot32BitConstants(6, 6, constants, 0);
  list->SetComputeRootUnorderedAccessView(7, g_buffer->GetGPUVirtualAddress());
  compute::UavBarrier(list);  // drain any prior UAV read of g_buffer before FitView writes it
  list->SetPipelineState(g_pipeline);
  list->Dispatch(1, kGridY, 1);  // a thread group a row of the grid (scene_fit.hlsl)
  // Its counts into the log's ring and its verdict into the predicate (from UNORDERED_ACCESS, where the dispatch
  // promoted it), then back for our passes; explicitly transition the predicate COPY_DEST -> PREDICATION before
  // returning to COMMON so the GPU front-end flushes predication reads when ReplaceWhereFits runs immediately after.
  compute::Transition(list, g_buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  const uint64_t record = g_records.fetch_add(1);
  list->CopyBufferRegion(g_readback, (record % kReadbackSlots) * kBytes, g_buffer, 0, kBytes);
  list->CopyBufferRegion(g_predicate, 0, g_buffer, 0, 4);
  list->CopyBufferRegion(g_prev_predicate, 0, g_buffer, kPrevVerdictAt * 4, 4);
  compute::Transition(list, g_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PREDICATION);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PREDICATION);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
}

void RecordMarks(ID3D12GraphicsCommandList* list, const MarkInputs& in) {
  if (!ready() || in.depth.ptr == 0 || in.gbuffer_b.ptr == 0 || in.view == 0 || in.width == 0 || in.height == 0 ||
      in.width > kMostWidth || in.height > kMostHeight)
    return;
  list->SetComputeRootSignature(g_marks_root);
  list->SetComputeRootDescriptorTable(0, in.depth);
  list->SetComputeRootDescriptorTable(1, in.gbuffer_b);
  list->SetComputeRootConstantBufferView(2, in.view);
  list->SetComputeRootUnorderedAccessView(3, g_buffer->GetGPUVirtualAddress());
  compute::UavBarrier(list);  // (another view's passes may be reading its marks)
  list->SetPipelineState(g_marks_pipeline);
  list->Dispatch(FF7RT_BODY_MARKS_ROW(in.width), in.height, 1);
  compute::UavBarrier(list);
}

// D3D12 skips the commands under a predicate where its value matches the operation: EQUAL_ZERO skips them where the
// verdict is 0 (fits), so they run only where it does not fit.
void BeginPredicate(ID3D12GraphicsCommandList* list, Run run) {
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PREDICATION);
  Predicate(list, run);
}

void Predicate(ID3D12GraphicsCommandList* list, Run run) {
  list->SetPredication(
      g_predicate, 0,
      run == Run::kWhereNotFits ? D3D12_PREDICATION_OP_EQUAL_ZERO : D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
}

void EndPredicate(ID3D12GraphicsCommandList* list) {
  list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
}

void BeginPrevPredicate(ID3D12GraphicsCommandList* list, Run run) {
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PREDICATION);
  list->SetPredication(
      g_prev_predicate, 0,
      run == Run::kWhereNotFits ? D3D12_PREDICATION_OP_EQUAL_ZERO : D3D12_PREDICATION_OP_NOT_EQUAL_ZERO);
}

void EndPrevPredicate(ID3D12GraphicsCommandList* list) {
  list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
}

bool Read(Counts* out) {
  const uint64_t records = g_records.load();
  if (g_mapped == nullptr || records < kReadbackSlots) return false;
  uint32_t w[kWords];
  memcpy(w, g_mapped + (records % kReadbackSlots) * kBytes, kBytes);  // the oldest slot
  *out = {w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[kThroughAt], w[kInsideAt]};
  return true;
}

bool ReadNamed(Named* out) {
  const uint64_t records = g_records.load();
  if (g_mapped == nullptr || records < kReadbackSlots) return false;
  uint32_t w[kWords];
  memcpy(w, g_mapped + (records % kReadbackSlots) * kBytes, kBytes);  // the oldest slot: record - kReadbackSlots
  out->record = records - kReadbackSlots;
  out->verdict = w[0];
  out->serial = w[kSerialAt];
  out->frame = w[kFrameAt];
  memcpy(out->names, w + kNamesAt, sizeof(out->names));
  memcpy(out->met, w + kMetAt, sizeof(out->met));
  return true;
}

}  // namespace ff7rt::scene_fit
