// SPDX-License-Identifier: MIT

#include "geometry/scene_fit.hpp"

#include <cstring>
#include <mutex>
#include <vector>

#include "capture/native_leaf.hpp"
#include "common/gpu_markers.hpp"
#include "gpu/compute.hpp"
#include "kBodyMarks.h"
#include "kRayLift.h"
#include "kRayLiftSpread.h"
#include "kSceneFit.h"

namespace ff7rt::scene_fit {
namespace {

constexpr uint32_t kBytes = kWords * 4;
constexpr uint32_t kReadbackSlots = 8;  // read the oldest only after its GPU marker
constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pipeline = nullptr;
ID3D12RootSignature* g_marks_root = nullptr;
ID3D12PipelineState* g_marks_pipeline = nullptr;
ID3D12RootSignature* g_lift_root = nullptr;
ID3D12PipelineState* g_lift_pipeline = nullptr;    // each pixel's own
ID3D12PipelineState* g_spread_pipeline = nullptr;  // and by those round it
ID3D12Resource* g_buffer = nullptr;
ID3D12Resource* g_readback = nullptr;
ID3D12Resource* g_direct_predicate = nullptr;
ID3D12Resource* g_direct_flags = nullptr;
uint32_t* g_direct_mapped = nullptr;
ID3D12Resource* g_predicate = nullptr;  // the verdict's copy (its first word; the second stays 0), at rest in COMMON
ID3D12Resource* g_prev_predicate = nullptr;  // verdict prior to latest Record() (what AtLightingDraw predicated on)
const uint8_t* g_mapped = nullptr;
uint64_t g_records = 0;
struct Feedback {
  const void* owner = nullptr;
  uint64_t record = 0;
  bool unread = false;
  bool discarded = false;
};
Feedback g_feedback[kReadbackSlots];
std::mutex g_read_mutex;
ff7r::gpu::ReadbackRing<kReadbackSlots> g_ring;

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
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5));
  leaf::Append(params);
  g_root = compute::MakeRootSignature(device, params, "the scene's fit", error, D3D12_ROOT_SIGNATURE_FLAG_NONE,
                                      &leaf::sampler);
  if (g_root == nullptr) return false;
  g_pipeline = compute::MakePipeline(device, g_root, kSceneFit, sizeof(kSceneFit), "the scene's fit", error);
  if (g_pipeline == nullptr) return false;
  // body_marks.hlsl: t0 and t1 one-descriptor tables (the game's scene depth and G-buffer B), t2-t5 the TLAS, records,
  // UV soup and masks, b1 the View, b0 space99 the alpha limits, the word that says whether the view gets ray lifts,
  // whether it has the base colour and the frame, u0 the buffer.
  static const D3D12_DESCRIPTOR_RANGE1 gbuffer_b = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0};
  params = {compute::RootTable(&depth), compute::RootTable(&gbuffer_b)};
  for (UINT t = 2; t <= 5; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 99, 6));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  static const D3D12_DESCRIPTOR_RANGE1 colour = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 6, 0, kVolatile, 0};
  params.push_back(compute::RootTable(&colour));  // G-buffer C
  g_marks_root = compute::MakeRootSignature(device, params, "the body marks", error);
  if (g_marks_root == nullptr) return false;
  g_marks_pipeline =
      compute::MakePipeline(device, g_marks_root, kBodyMarks, sizeof(kBodyMarks), "the body marks", error);
  if (g_marks_pipeline == nullptr) return false;
  // ray_lift.hlsl: t0-t2 one-descriptor tables (the game's scene depth, G-buffers A and B), t3-t6 the TLAS, records, UV
  // soup and masks, b1 the View, b0 space99 the alpha limits and the frame, u0 the buffer.
  static const D3D12_DESCRIPTOR_RANGE1 lift_a = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0},
                                       lift_b = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, kVolatile, 0};
  params = {compute::RootTable(&depth), compute::RootTable(&lift_a), compute::RootTable(&lift_b)};
  for (UINT t = 3; t <= 6; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 99, 4));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  g_lift_root = compute::MakeRootSignature(device, params, "the ray lifts", error);
  if (g_lift_root == nullptr) return false;
  g_lift_pipeline = compute::MakePipeline(device, g_lift_root, kRayLift, sizeof(kRayLift), "the ray lifts", error);
  if (g_lift_pipeline == nullptr) return false;
  g_spread_pipeline = compute::MakePipeline(device, g_lift_root, kRayLiftSpread, sizeof(kRayLiftSpread),
                                            "the ray lifts' spread", error);
  if (g_spread_pipeline == nullptr) return false;
  g_buffer = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kOurBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_COMMON);
  g_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kBytes} * kReadbackSlots,
                                   D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  g_direct_predicate =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, 8, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
  g_direct_flags = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, sizeof(uint32_t) * kDirectViews,
                                       D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  D3D12_RANGE none{0, 0};
  void* flags = nullptr;
  if (!g_direct_predicate || !g_direct_flags || FAILED(g_direct_flags->Map(0, &none, &flags)) || !flags) {
    *error = "could not allocate the direct draw fallback";
    return false;
  }
  g_direct_mapped = static_cast<uint32_t*>(flags);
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
  std::lock_guard lock(g_read_mutex);
  g_ring = {};
  for (auto& entry : g_feedback) entry = {};
  g_records = 0;
  if (g_readback != nullptr && g_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_readback->Unmap(0, &none);
  }
  g_mapped = nullptr;
  if (g_direct_mapped) g_direct_flags->Unmap(0, nullptr);
  g_direct_mapped = nullptr;
  compute::Release(g_direct_flags);
  compute::Release(g_direct_predicate);
  g_direct_flags = g_direct_predicate = nullptr;
  for (IUnknown* p :
       {static_cast<IUnknown*>(g_pipeline), static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_marks_pipeline),
        static_cast<IUnknown*>(g_marks_root), static_cast<IUnknown*>(g_lift_pipeline),
        static_cast<IUnknown*>(g_spread_pipeline), static_cast<IUnknown*>(g_lift_root),
        static_cast<IUnknown*>(g_buffer), static_cast<IUnknown*>(g_readback), static_cast<IUnknown*>(g_predicate),
        static_cast<IUnknown*>(g_prev_predicate)})
    compute::Release(p);
  g_pipeline = g_marks_pipeline = g_lift_pipeline = g_spread_pipeline = nullptr;
  g_root = g_marks_root = g_lift_root = nullptr;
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

bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, const void* owner) {
  if (!ready() || in.depth.ptr == 0 || in.view == 0 || in.tlas == 0) return false;
  bool recorded = false;
  list->SetComputeRootSignature(g_root);
  list->SetComputeRootShaderResourceView(8, in.leaf_positions ? in.leaf_positions : in.uv_soup);
  leaf::Pass native(list);
  native.Bind(0, {in.depth}, 9, in.leaf_positions != 0);
  list->SetComputeRootDescriptorTable(0, native.Use(0, in.depth));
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
  {
    std::lock_guard lock(g_read_mutex);
    ff7r::gpu::MarkRecording end;
    auto& entry = g_feedback[g_records % kReadbackSlots];
    if (!entry.unread && g_ring.Begin(g_records, list, end)) {
      entry = {owner, g_records, owner != nullptr, false};
      recorded = true;
      list->CopyBufferRegion(g_readback, (g_records % kReadbackSlots) * kBytes, g_buffer, 0, kBytes);
      ++g_records;
    }
  }
  list->CopyBufferRegion(g_predicate, 0, g_buffer, 0, 4);
  list->CopyBufferRegion(g_prev_predicate, 0, g_buffer, kPrevVerdictAt * 4, 4);
  compute::Transition(list, g_buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PREDICATION);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PREDICATION);
  compute::Transition(list, g_prev_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
  return recorded;
}

void EndRecording(const void* owner, bool submitted) {
  if (!owner) return;
  std::lock_guard lock(g_read_mutex);
  for (auto& entry : g_feedback) {
    if (entry.owner != owner) continue;
    entry.owner = nullptr;
    if (submitted) continue;
    g_ring.markers.progress.Cancel(g_ring.tickets[entry.record % kReadbackSlots]);
    entry.unread = false;
    entry.discarded = true;
  }
}

void RecordMarks(ID3D12GraphicsCommandList* list, const MarkInputs& in) {
  if (!ready() || in.depth.ptr == 0 || in.gbuffer_b.ptr == 0 || in.view == 0 || in.tlas == 0 || in.width == 0 ||
      in.height == 0 || in.width > kMostWidth || in.height > kMostHeight)
    return;
  const D3D12_GPU_VIRTUAL_ADDRESS views[4] = {in.tlas, in.records, in.uv_soup, in.masks};
  const bool lifts = in.gbuffer_a.ptr != 0 && BufferBytes(in.width, in.height) <= kOurBytes;
  list->SetComputeRootSignature(g_marks_root);
  list->SetComputeRootDescriptorTable(0, in.depth);
  list->SetComputeRootDescriptorTable(1, in.gbuffer_b);
  for (UINT i = 0; i < 4; ++i) list->SetComputeRootShaderResourceView(2 + i, views[i]);
  list->SetComputeRootConstantBufferView(6, in.view);
  const bool colour = lifts && in.gbuffer_c.ptr != 0;
  const uint32_t head = lifts ? FF7RT_RAY_LIFTS_TAG | FF7RT_RAY_LIFTS_ROW(in.width) : 0;
  const uint32_t constants[6] = {
      in.alpha_limits[0], in.alpha_limits[1], in.alpha_limits[2], head, colour ? 1u : 0u, in.frame};
  list->SetComputeRoot32BitConstants(7, 6, constants, 0);
  list->SetComputeRootDescriptorTable(9, colour ? in.gbuffer_c : in.gbuffer_b);
  list->SetComputeRootUnorderedAccessView(8, g_buffer->GetGPUVirtualAddress());
  compute::UavBarrier(list);  // (another view's passes may be reading its marks)
  list->SetPipelineState(g_marks_pipeline);
  list->Dispatch(FF7RT_BODY_MARKS_ROW(in.width),
                 (in.height + FF7RT_BODY_MARKS_GROUP_ROWS - 1) / FF7RT_BODY_MARKS_GROUP_ROWS, 1);
  if (lifts) {  // (words of its own: no barrier between the two)
    list->SetComputeRootSignature(g_lift_root);
    list->SetComputeRootDescriptorTable(0, in.depth);
    list->SetComputeRootDescriptorTable(1, in.gbuffer_a);
    list->SetComputeRootDescriptorTable(2, in.gbuffer_b);
    for (UINT i = 0; i < 4; ++i) list->SetComputeRootShaderResourceView(3 + i, views[i]);
    list->SetComputeRootConstantBufferView(7, in.view);
    list->SetComputeRoot32BitConstants(8, 3, in.alpha_limits, 0);
    list->SetComputeRoot32BitConstants(8, 1, &in.frame, 3);
    list->SetComputeRootUnorderedAccessView(9, g_buffer->GetGPUVirtualAddress());
    list->SetPipelineState(g_lift_pipeline);
    list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
    compute::UavBarrier(list);
    list->SetPipelineState(g_spread_pipeline);
    list->Dispatch((in.width + 7) / 8, (in.height + 7) / 8, 1);
  }
  compute::UavBarrier(list);
}

// The low word is the fit at the first light. The high word is read by the GPU
// only after the list is closed, so even a missing composite leaves the original
// draw enabled. Each view records this copy before its first predicated draw.
bool PrepareDirect(ID3D12GraphicsCommandList* list, uint32_t bank) {
  if (!ready() || bank >= kDirectViews || !g_direct_mapped) return false;
  g_direct_mapped[bank] = 1;
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
  compute::Transition(list, g_direct_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyBufferRegion(g_direct_predicate, 0, g_predicate, 0, 4);
  list->CopyBufferRegion(g_direct_predicate, 4, g_direct_flags, bank * 4, 4);
  compute::Transition(list, g_predicate, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  compute::Transition(list, g_direct_predicate, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

void CommitDirect(uint32_t bank) {
  if (g_direct_mapped && bank < kDirectViews) g_direct_mapped[bank] = 0;
}

void BeginDirectDraw(ID3D12GraphicsCommandList* list) {
  compute::Transition(list, g_direct_predicate, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PREDICATION);
  list->SetPredication(g_direct_predicate, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
}

void EndDirectDraw(ID3D12GraphicsCommandList* list) {
  list->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
  compute::Transition(list, g_direct_predicate, D3D12_RESOURCE_STATE_PREDICATION, D3D12_RESOURCE_STATE_COMMON);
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
  std::lock_guard lock(g_read_mutex);
  const auto records = g_records;
  if (g_mapped == nullptr || records < kReadbackSlots || g_feedback[records % kReadbackSlots].discarded ||
      !g_ring.Ready(records))
    return false;
  uint32_t w[kWords];
  memcpy(w, g_mapped + (records % kReadbackSlots) * kBytes, kBytes);  // the oldest slot
  *out = {w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[kThroughAt], w[kInsideAt], w[FF7RT_RAY_LIFTS_SEEN]};
  return true;
}

static bool DecodeNamed(uint64_t record, Named* out) {
  if (!g_mapped || g_feedback[record % kReadbackSlots].discarded || !g_ring.Ready(record)) return false;
  uint32_t w[kWords];
  memcpy(w, g_mapped + (record % kReadbackSlots) * kBytes, kBytes);
  out->record = record;
  out->verdict = w[0];
  out->serial = w[kSerialAt];
  out->frame = w[kFrameAt];
  memcpy(out->names, w + kNamesAt, sizeof(out->names));
  memcpy(out->met, w + kMetAt, sizeof(out->met));
  return true;
}

bool ReadNamed(Named* out) {
  std::lock_guard lock(g_read_mutex);
  return g_records >= kReadbackSlots && DecodeNamed(g_records - kReadbackSlots, out);
}

bool TakeNamed(Named* out) {
  std::lock_guard lock(g_read_mutex);
  Feedback* first = nullptr;
  for (auto& entry : g_feedback)
    if (entry.unread && (!first || entry.record < first->record)) first = &entry;
  if (!first || first->owner || !DecodeNamed(first->record, out)) return false;
  first->unread = false;
  return true;
}

}  // namespace ff7rt::scene_fit
