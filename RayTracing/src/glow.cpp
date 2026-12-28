// Stage 7 item 6: light from what glows (glow.hpp): the find on the GPU and its readback.
// SPDX-License-Identifier: MIT

#include "glow.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "kGlowClear.h"
#include "kGlowFind.h"
#include "kGlowOpen.h"
#include "kGlowPieces.h"

namespace ff7rt::glow {

namespace {

// The readback ring: a slot a find, each read once the GPU has written its mark (the header's last word: the stamp and
// one, after all the work before it) or it is kReadFrames frames old (done long since: the sky's readback, gi.cpp,
// reads its ring so), its stamp checked against the one recorded. A find a frame at most fills kReadFrames slots before
// its first is read.
constexpr uint32_t kReadbackSlots = kReadFrames;
constexpr uint32_t kMarkAt = 12;
constexpr uint32_t kConstants = 12;
enum Param : UINT { kInstances = 0, kRecords, kAlbedoRecords, kSections, kSoup, kWork, kView, kConstantsParam, kScene };

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_clear = nullptr;
ID3D12PipelineState* g_find = nullptr;
ID3D12PipelineState* g_pieces = nullptr;
ID3D12PipelineState* g_open = nullptr;
ID3D12Resource* g_work = nullptr;      // glow_shared.h's layout (a default heap; COMMON between finds)
ID3D12Resource* g_readback = nullptr;  // kReadbackSlots of FF7RT_GLOW_SLOT_BYTES, mapped for good
const uint8_t* g_mapped = nullptr;
uint32_t g_stamps[kReadbackSlots] = {};  // each slot's find's stamp
FindView g_views[kReadbackSlots];        // ... and its view
uint64_t g_finds = 0;                    // finds recorded since Initialize
uint64_t g_read = 0;                     // finds read (not `latest`): the next to read
// R4: the pixel pass's glow counts' ring (RecordSeen), kSeenSlots of FF7RT_GLOW_SEEN_BYTES, mapped for good.
ID3D12Resource* g_seen = nullptr;
const uint8_t* g_seen_mapped = nullptr;
uint32_t g_seen_frames[kSeenSlots] = {};
uint64_t g_seen_generations[kSeenSlots] = {};
uint64_t g_seen_records = 0;  // recorded since Initialize
uint64_t g_seen_read = 0;     // records up to this one read or passed

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT t = 0; t <= 4; ++t) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, t));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1));
  params.push_back(compute::RootConstants(0, 0, kConstants));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5));  // (GlowOpen's: the scene's TLAS)
  g_root = compute::MakeRootSignature(device, params, "the glow lights' find", error);
  if (g_root == nullptr) return false;
  g_clear = compute::MakePipeline(device, g_root, kGlowClear, sizeof(kGlowClear), "the glow find's clear", error);
  if (g_clear == nullptr) return false;
  g_find = compute::MakePipeline(device, g_root, kGlowFind, sizeof(kGlowFind), "the glow find", error);
  if (g_find == nullptr) return false;
  g_pieces = compute::MakePipeline(device, g_root, kGlowPieces, sizeof(kGlowPieces), "the glow lights' pieces", error);
  if (g_pieces == nullptr) return false;
  g_open = compute::MakePipeline(device, g_root, kGlowOpen, sizeof(kGlowOpen), "how open the glow lights are", error);
  if (g_open == nullptr) return false;
  g_work = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, FF7RT_GLOW_WORK_BYTES,
                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kReadbackSlots} * FF7RT_GLOW_SLOT_BYTES,
                                   D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  void* mapped = nullptr;
  if (g_work == nullptr || g_readback == nullptr || FAILED(g_readback->Map(0, nullptr, &mapped)) || mapped == nullptr) {
    *error = "the glow lights' buffers were not made";
    return false;
  }
  g_mapped = static_cast<const uint8_t*>(mapped);
  memset(g_stamps, 0, sizeof(g_stamps));
  g_finds = 0;
  g_read = 0;
  g_seen = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSeenSlots} * FF7RT_GLOW_SEEN_BYTES,
                               D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  void* seen_mapped = nullptr;
  if (g_seen == nullptr || FAILED(g_seen->Map(0, nullptr, &seen_mapped)) || seen_mapped == nullptr) {
    *error = "the glow lights' counts' readback was not made";
    return false;
  }
  g_seen_mapped = static_cast<const uint8_t*>(seen_mapped);
  memset(g_seen_frames, 0, sizeof(g_seen_frames));
  g_seen_records = 0;
  g_seen_read = 0;
  g_seen->SetName(L"FF7RT glow counts readback");
  g_work->SetName(L"FF7RT glow find");
  g_readback->SetName(L"FF7RT glow readback");
  return true;
}

void Shutdown() {
  if (g_readback != nullptr && g_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_readback->Unmap(0, &none);
  }
  g_mapped = nullptr;
  if (g_seen != nullptr && g_seen_mapped != nullptr) {
    const D3D12_RANGE none = {0, 0};
    g_seen->Unmap(0, &none);
  }
  g_seen_mapped = nullptr;
  for (IUnknown* p : {static_cast<IUnknown*>(g_root), static_cast<IUnknown*>(g_clear), static_cast<IUnknown*>(g_find),
                      static_cast<IUnknown*>(g_pieces), static_cast<IUnknown*>(g_open), static_cast<IUnknown*>(g_work),
                      static_cast<IUnknown*>(g_readback), static_cast<IUnknown*>(g_seen)})
    compute::Release(p);
  g_root = nullptr;
  g_clear = g_find = g_pieces = g_open = nullptr;
  g_work = g_readback = g_seen = nullptr;
  g_finds = 0;
  g_read = 0;
  g_seen_records = 0;
  g_seen_read = 0;
}

bool ready() {
  return g_mapped != nullptr && g_pieces != nullptr;
}

ID3D12Resource* WorkBuffer() {
  return g_work;
}

void RecordFind(ID3D12GraphicsCommandList* list, const FindInputs& in, uint32_t frame, const Settings& settings,
                const FindView& view, ID3D12QueryHeap* steps) {
  if (!ready() || in.instances == 0 || in.records == 0 || in.albedo_records == 0 || in.sections == 0 || in.soup == 0 ||
      in.view == 0)
    return;
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->SetComputeRootSignature(g_root);
  const D3D12_GPU_VIRTUAL_ADDRESS views[5] = {in.instances, in.records, in.albedo_records, in.sections, in.soup};
  for (UINT i = 0; i < 5; ++i) list->SetComputeRootShaderResourceView(kInstances + i, views[i]);
  list->SetComputeRootUnorderedAccessView(kWork, g_work->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(kView, in.view);
  constexpr uint32_t slots = capture::Manager::kSceneDrawSlots;
  uint32_t constants[kConstants] = {in.environment,
                                    slots,
                                    in.alpha_records,
                                    in.section_slots,
                                    in.soup_triangles,
                                    0,
                                    FF7RT_GLOW_MAX_FOUND,
                                    frame,
                                    FF7RT_GLOW_MAX_PIECES,
                                    0,
                                    0,
                                    0};
  memcpy(&constants[5], &settings.min_nits, 4);
  memcpy(&constants[9], &settings.split_radius, 4);
  memcpy(&constants[10], &settings.piece_size, 4);
  memcpy(&constants[11], &settings.min_share, 4);
  list->SetComputeRoot32BitConstants(kConstantsParam, kConstants, constants, 0);
  const auto step = [&](UINT query) {
    if (steps != nullptr) list->EndQuery(steps, D3D12_QUERY_TYPE_TIMESTAMP, query);
  };
  list->SetPipelineState(g_clear);
  list->Dispatch(1, 1, 1);
  compute::UavBarrier(list);
  step(1);
  list->SetPipelineState(g_find);
  list->Dispatch((slots + 63) / 64, 1, 1);
  compute::UavBarrier(list);
  step(2);
  list->SetPipelineState(g_pieces);
  list->Dispatch(FF7RT_GLOW_MAX_FOUND, 1, 1);
  compute::UavBarrier(list);
  step(3);
  if (in.tlas != 0) {
    list->SetComputeRootShaderResourceView(kScene, in.tlas);
    list->SetPipelineState(g_open);
    list->Dispatch(FF7RT_GLOW_MAX_PIECES, 1, 1);  // (a group a piece)
  }
  step(4);
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  const uint32_t slot = static_cast<uint32_t>(g_finds % kReadbackSlots);
  const uint64_t at = uint64_t{slot} * FF7RT_GLOW_SLOT_BYTES;
  list->CopyBufferRegion(g_readback, at, g_work, 0, 16);
  list->CopyBufferRegion(g_readback, at + 16, g_work, FF7RT_GLOW_OUT_AT,
                         uint64_t{FF7RT_GLOW_MAX_PIECES} * FF7RT_GLOW_PIECE_BYTES);
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  // (The header's copy left a 0 there.)
  ID3D12GraphicsCommandList2* writes = nullptr;
  if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&writes)))) {
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER mark = {g_readback->GetGPUVirtualAddress() + at + kMarkAt, frame + 1};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE after = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    writes->WriteBufferImmediate(1, &mark, &after);
    writes->Release();
  }
  g_stamps[slot] = frame;
  g_views[slot] = view;
  ++g_finds;
}

bool ReadPieces(bool latest, std::vector<Piece>* out, uint32_t* found, uint32_t* made, FindView* view, uint32_t frame) {
  out->clear();
  if (found != nullptr) *found = 0;
  if (made != nullptr) *made = 0;
  if (g_mapped == nullptr || g_finds == 0) return false;
  uint32_t slot = static_cast<uint32_t>((g_finds - 1) % kReadbackSlots);
  if (!latest) {
    g_read = std::max(g_read, g_finds - std::min<uint64_t>(g_finds, kReadbackSlots));  // (none overwritten unread)
    if (g_read == g_finds) return false;                                               // (each find read once)
    slot = static_cast<uint32_t>(g_read % kReadbackSlots);
    const auto* mark =
        reinterpret_cast<const volatile uint32_t*>(g_mapped + uint64_t{slot} * FF7RT_GLOW_SLOT_BYTES + kMarkAt);
    const bool done = *mark == g_stamps[slot] + 1;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (frame == ~0u || (!done && frame - g_stamps[slot] < kReadFrames)) return false;
    ++g_read;
  }
  const uint8_t* bytes = g_mapped + uint64_t{slot} * FF7RT_GLOW_SLOT_BYTES;
  uint32_t header[3];
  memcpy(header, bytes, sizeof(header));
  if (header[1] != g_stamps[slot]) return false;
  const uint32_t n = std::min<uint32_t>(header[2], FF7RT_GLOW_MAX_PIECES);
  out->resize(n);
  if (n != 0) memcpy(out->data(), bytes + 16, size_t{n} * sizeof(Piece));
  if (found != nullptr) *found = header[0];
  if (made != nullptr) *made = header[2];
  if (view != nullptr) *view = g_views[slot];
  return true;
}

void RecordSeen(ID3D12GraphicsCommandList* list, ID3D12Resource* work, uint64_t at, uint32_t frame,
                uint64_t generation) {
  if (g_seen_mapped == nullptr || work == nullptr) return;
  const uint32_t slot = static_cast<uint32_t>(g_seen_records % kSeenSlots);
  compute::Transition(list, work, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyBufferRegion(g_seen, uint64_t{slot} * FF7RT_GLOW_SEEN_BYTES, work, at, FF7RT_GLOW_SEEN_BYTES);
  compute::Transition(list, work, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  g_seen_frames[slot] = frame & 0xFFFFu;
  g_seen_generations[slot] = generation;
  ++g_seen_records;
}

bool ReadSeen(SeenRecord* out) {
  if (g_seen_mapped == nullptr) return false;
  // From the newest recorded down to the oldest whose slot is not yet taken again (a slot holds its record until the
  // one kSeenSlots on is recorded, on this thread): the first whose stamp is its frame's is done on the GPU (a read in
  // the copy's midst mixes two frames' counts: harmless to running sums).
  for (uint64_t r = g_seen_records; r > g_seen_read && r + kSeenSlots > g_seen_records; --r) {
    const uint32_t slot = static_cast<uint32_t>((r - 1) % kSeenSlots);
    const uint8_t* bytes = g_seen_mapped + uint64_t{slot} * FF7RT_GLOW_SEEN_BYTES;
    uint32_t header[2];
    memcpy(header, bytes, sizeof(header));
    if (header[0] != (0x10000u | g_seen_frames[slot])) continue;
    out->frame = g_seen_frames[slot];
    out->generation = g_seen_generations[slot];
    out->lights = std::min<uint32_t>(header[1], FF7RT_GLOW_MAX_LIGHTS);
    out->counts.assign(out->lights, SeenCounts{});
    static_assert(sizeof(SeenCounts) == 12, "glow_shared.h's counts");
    for (uint32_t copy = 0; copy < FF7RT_GLOW_SEEN_STRIPES; ++copy) {  // (summed: glow_shared.h's copies)
      const uint8_t* from = bytes + 16 + size_t{copy} * FF7RT_GLOW_MAX_LIGHTS * sizeof(SeenCounts);
      for (uint32_t i = 0; i < out->lights; ++i) {
        SeenCounts c;
        memcpy(&c, from + size_t{i} * sizeof(SeenCounts), sizeof(c));
        out->counts[i].picks += c.picks;
        out->counts[i].through += c.through;
        out->counts[i].met += c.met;
      }
    }
    g_seen_read = r;
    return true;
  }
  return false;
}

}  // namespace ff7rt::glow
