// SPDX-License-Identifier: MIT

#include "lamps/lamp_scan.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <utility>

#include "geometry/scene_fit.hpp"
#include "geometry/scene_places.h"
#include "gpu/compute.hpp"
#include "kLampScanClear.h"
#include "kLampScanCopies.h"
#include "kLampScanFind.h"
#include "kLampScanFindUav.h"
#include "kLampScanLook.h"
#include "kLampScanMatch.h"
#include "kLampScanName.h"
#include "kLampScanNameUav.h"
#include "kLampScanPropCopies.h"
#include "lamps/lamp_scan.h"

namespace ff7rt::lamp_scan {
namespace {

// A slot a frame of the readback and of the places to look at: read once the GPU has written its mark, or after so many
// frames (long done then).
constexpr uint32_t kSlots = 4;
constexpr uint32_t kMarkAt = 12;
constexpr uint32_t kLookBytes = FF7RT_SCAN_ASK_AT + FF7RT_SCAN_ASK_BYTES;
constexpr float kFarthest = 10000;  // cm
// What is darker than this (nits), or than this share of the picture's white, is no lamp to the eye. What is so many
// times as bright as white looks no brighter than that. (In the ship's hall the glass of the wall lamps and of the
// bulbs is 6 to 10 times as bright as white and that of the chandeliers 30: with this and what a lamp gives for what it
// shows, found_lamps.hpp, those light the carpet under them as the artists' light does.)
constexpr float kLeastNits = 5, kLeastOfWhite = 0.5f, kMostOfWhite = 10;
constexpr uint32_t kConstants = 9;
enum Param : UINT { kDepth, kPicture, kLooks, kScene, kInstances, kPlaces, kWork, kFit, kView, kConstantsParam };
static_assert(sizeof(Look) == 16, "lamp_scan.hlsl's Looks");
static_assert(sizeof(Copy) == FF7RT_SCAN_COPY_BYTES, "lamp_scan.hlsl's Copies");
static_assert(FF7RT_SCAN_BYTES % 16 == 0, "lamp_scan.hlsl's Clear");

// Its passes for one form of the picture: ours by its rows, or the game's own.
struct Form {
  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState* clear = nullptr;
  ID3D12PipelineState* find = nullptr;
  ID3D12PipelineState* look = nullptr;
  ID3D12PipelineState* name = nullptr;
  ID3D12PipelineState* copies = nullptr;
  ID3D12PipelineState* match = nullptr;
  ID3D12PipelineState* prop_copies = nullptr;
};
struct Slot {
  uint32_t frame = 0;
  float camera[3] = {};
  double seconds = 0;
  float least = 0;
  std::vector<uint32_t> ids;
  uint32_t asked = 0, environment = 0;
};

std::mutex g_mutex;
Form g_rows, g_uav;
ID3D12Resource* g_work = nullptr;      // lamp_scan.h's layout, COMMON between scans
ID3D12Resource* g_readback = nullptr;  // kSlots of it, mapped for good
ID3D12Resource* g_looks = nullptr;     // kSlots of the places, mapped for good
const uint8_t* g_mapped = nullptr;
uint8_t* g_looks_mapped = nullptr;
Slot g_slots[kSlots];
uint64_t g_recorded = 0, g_read = 0;
std::vector<Look> g_places;
std::vector<uint32_t> g_ids;
Ask g_ask;

bool Make(ID3D12Device* device, bool uav, Form* form, std::string* error) {
  constexpr auto loose = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
  const D3D12_DESCRIPTOR_RANGE1 depth = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, loose, 0};
  const D3D12_DESCRIPTOR_RANGE1 target = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 4, 0, loose, 0};
  constexpr auto still = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  form->root = compute::MakeRootSignature(
      device,
      {compute::RootTable(&depth),
       uav ? compute::RootTable(&target) : compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3, 0, still),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1), compute::RootConstants(0, 99, kConstants)},
      "the search for lamps", error);
  if (form->root == nullptr) return false;
  const auto make = [&](const void* code, size_t size) {
    return compute::MakePipeline(device, form->root, code, size, "the search for lamps", error);
  };
  form->clear = make(kLampScanClear, sizeof(kLampScanClear));
  form->find = uav ? make(kLampScanFindUav, sizeof(kLampScanFindUav)) : make(kLampScanFind, sizeof(kLampScanFind));
  form->look = make(kLampScanLook, sizeof(kLampScanLook));
  form->name = uav ? make(kLampScanNameUav, sizeof(kLampScanNameUav)) : make(kLampScanName, sizeof(kLampScanName));
  form->copies = make(kLampScanCopies, sizeof(kLampScanCopies));
  form->match = make(kLampScanMatch, sizeof(kLampScanMatch));
  form->prop_copies = make(kLampScanPropCopies, sizeof(kLampScanPropCopies));
  return form->clear != nullptr && form->find != nullptr && form->look != nullptr && form->name != nullptr &&
         form->copies != nullptr && form->match != nullptr && form->prop_copies != nullptr;
}

void Free(Form* form) {
  for (ID3D12PipelineState* p :
       {form->clear, form->find, form->look, form->name, form->copies, form->match, form->prop_copies})
    compute::Release(p);
  compute::Release(form->root);
  *form = {};
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  std::lock_guard lock(g_mutex);
  if (!Make(device, false, &g_rows, error) || !Make(device, true, &g_uav, error)) return false;
  g_work = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, FF7RT_SCAN_BYTES,
                               D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  g_readback = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSlots} * FF7RT_SCAN_BYTES,
                                   D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  g_looks = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSlots} * kLookBytes, D3D12_RESOURCE_FLAG_NONE,
                                D3D12_RESOURCE_STATE_GENERIC_READ);
  void *read = nullptr, *write = nullptr;
  const D3D12_RANGE none = {0, 0};
  if (g_work == nullptr || g_readback == nullptr || g_looks == nullptr || FAILED(g_readback->Map(0, nullptr, &read)) ||
      FAILED(g_looks->Map(0, &none, &write))) {
    *error = "the search for lamps: its buffers were not made";
    return false;
  }
  g_mapped = static_cast<const uint8_t*>(read);
  g_looks_mapped = static_cast<uint8_t*>(write);
  g_work->SetName(L"FF7RT lamp scan");
  g_readback->SetName(L"FF7RT lamp scan readback");
  g_looks->SetName(L"FF7RT lamp scan places");
  return true;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  g_mapped = nullptr;
  g_looks_mapped = nullptr;
  Free(&g_rows);
  Free(&g_uav);
  for (ID3D12Resource** r : {&g_work, &g_readback, &g_looks}) {
    compute::Release(*r);
    *r = nullptr;
  }
  g_recorded = g_read = 0;
  g_places.clear();
  g_ids.clear();
  g_ask = {};
}

bool ready() {
  std::lock_guard lock(g_mutex);
  return g_mapped != nullptr && g_looks_mapped != nullptr;
}

void LookAt(const std::vector<Look>& looks, const std::vector<uint32_t>& ids, const Ask& ask) {
  std::lock_guard lock(g_mutex);
  g_places = looks;
  g_ids = ids;
  g_places.resize(std::min<size_t>({looks.size(), ids.size(), FF7RT_SCAN_LOOKS}));
  g_ids.resize(g_places.size());
  g_ask = ask;
}

bool Record(ID3D12GraphicsCommandList* list, const Inputs& in) {
  std::lock_guard lock(g_mutex);
  const bool uav = in.picture.ptr != 0;
  if (g_mapped == nullptr || g_looks_mapped == nullptr || in.depth.ptr == 0 || (!uav && in.rows == 0) || in.view == 0 ||
      in.tlas == 0 || in.fit == 0 || in.width == 0 || in.height == 0 || in.width > 0xFFFF || in.height > 0xFFFF ||
      !(in.pre_exposure > 0) || !std::isfinite(in.pre_exposure))
    return false;
  const Form& form = uav ? g_uav : g_rows;
  const uint32_t slot = static_cast<uint32_t>(g_recorded % kSlots);
  const uint64_t looks_at = uint64_t{slot} * kLookBytes, out_at = uint64_t{slot} * FF7RT_SCAN_BYTES;
  if (!g_places.empty()) memcpy(g_looks_mapped + looks_at, g_places.data(), g_places.size() * sizeof(Look));
  Slot& s = g_slots[slot];
  s.frame = in.frame;
  memcpy(s.camera, in.camera, sizeof(s.camera));
  s.seconds = in.seconds;
  s.least = std::max(kLeastNits, kLeastOfWhite / in.pre_exposure);
  s.ids = g_ids;
  s.asked = 0;
  if (const Ask ask = std::exchange(g_ask, {}); ask.id != 0 && in.instances != 0) {
    s.asked = ask.id;
    s.environment = in.instance_count;
    static_assert(sizeof(ask.glass) + sizeof(ask.facing) + sizeof(ask.within) == FF7RT_SCAN_ASK_BYTES);
    uint8_t* to = g_looks_mapped + looks_at + FF7RT_SCAN_ASK_AT;
    memcpy(to, &ask.glass, sizeof(ask.glass));
    memcpy(to + sizeof(ask.glass), ask.facing, sizeof(ask.facing));
    memcpy(to + sizeof(ask.glass) + sizeof(ask.facing), &ask.within, sizeof(ask.within));
  }
  const float inv_pre = 1 / in.pre_exposure;
  uint32_t constants[kConstants] = {in.frame, static_cast<uint32_t>(s.ids.size()), in.rows_pitch,
                                    in.width | in.height << 16};
  memcpy(&constants[4], &inv_pre, 4);
  memcpy(&constants[5], &s.least, 4);
  const float most = std::min(kMostOfWhite * inv_pre, static_cast<float>(FF7RT_SCAN_MOST_NITS));
  memcpy(&constants[6], &most, 4);
  memcpy(&constants[7], &kFarthest, 4);
  constants[8] = in.instance_count;
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->SetComputeRootSignature(form.root);
  list->SetComputeRootDescriptorTable(kDepth, in.depth);
  if (uav) list->SetComputeRootDescriptorTable(kPicture, in.picture);
  else list->SetComputeRootShaderResourceView(kPicture, in.rows);
  list->SetComputeRootShaderResourceView(kLooks, g_looks->GetGPUVirtualAddress() + looks_at);
  list->SetComputeRootShaderResourceView(kScene, in.tlas);
  // (Never null: only an ask reads it.)
  list->SetComputeRootShaderResourceView(kInstances, s.asked != 0 ? in.instances : g_looks->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(kPlaces, in.places != 0 ? in.places : g_looks->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(kWork, g_work->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(kFit, in.fit);
  list->SetComputeRootConstantBufferView(kView, in.view);
  list->SetComputeRoot32BitConstants(kConstantsParam, kConstants, constants, 0);
  list->SetPipelineState(form.clear);
  list->Dispatch((FF7RT_SCAN_BYTES / 16 + 63) / 64, 1, 1);
  compute::UavBarrier(list);
  if (in.prev_fits) scene_fit::BeginPrevPredicate(list, scene_fit::Run::kWhereFits);
  list->SetPipelineState(form.find);
  const uint32_t across = 8 * FF7RT_SCAN_STEP;
  list->Dispatch((in.width + across - 1) / across, (in.height + across - 1) / across, 1);
  if (!s.ids.empty()) {
    list->SetPipelineState(form.look);
    list->Dispatch((static_cast<uint32_t>(s.ids.size()) + 63) / 64, 1, 1);
  }
  if (s.asked != 0) {
    list->SetPipelineState(form.name);
    list->Dispatch(1, 1, 1);
    compute::UavBarrier(list);
    if (in.instance_count != 0) {
      list->SetPipelineState(form.copies);
      list->Dispatch(std::min((in.instance_count + 63) / 64, 65535u), 1, 1);
    }
    if (in.places != 0) {
      list->SetPipelineState(form.match);
      list->Dispatch(FF7RT_PLACES_MOST / 64, 1, 1);
      compute::UavBarrier(list);
      list->SetPipelineState(form.prop_copies);
      list->Dispatch(FF7RT_PLACES_MOST / 64, 1, 1);
    }
  }
  if (in.prev_fits) scene_fit::EndPrevPredicate(list);
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  list->CopyBufferRegion(g_readback, out_at, g_work, 0, FF7RT_SCAN_BYTES);
  compute::Transition(list, g_work, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  // (The copy left a 0 there.)
  ID3D12GraphicsCommandList2* writes = nullptr;
  if (SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&writes)))) {
    const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER mark = {g_readback->GetGPUVirtualAddress() + out_at + kMarkAt,
                                                       in.frame + 1};
    const D3D12_WRITEBUFFERIMMEDIATE_MODE after = D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT;
    writes->WriteBufferImmediate(1, &mark, &after);
    writes->Release();
  }
  ++g_recorded;
  return true;
}

bool Read(uint32_t frame, Scan* out) {
  std::lock_guard lock(g_mutex);
  if (g_mapped == nullptr) return false;
  for (;;) {
    g_read = std::max(g_read, g_recorded - std::min<uint64_t>(g_recorded, kSlots));  // (none written over)
    if (g_read == g_recorded) return false;
    const Slot& s = g_slots[g_read % kSlots];
    const uint8_t* bytes = g_mapped + (g_read % kSlots) * FF7RT_SCAN_BYTES;
    const bool done = *reinterpret_cast<const volatile uint32_t*>(bytes + kMarkAt) == s.frame + 1;
    std::atomic_thread_fence(std::memory_order_acquire);
    if (!done && frame - s.frame < kSlots) return false;
    ++g_read;
    uint32_t header[3];
    memcpy(header, bytes, sizeof(header));
    if (!done || header[1] != s.frame || header[0] > FF7RT_SCAN_MOST_CELLS) continue;
    *out = {};
    out->frame = s.frame;
    memcpy(out->camera, s.camera, sizeof(out->camera));
    out->seconds = s.seconds;
    out->least = s.least;
    out->farthest = kFarthest;
    out->ids = s.ids;
    out->seen.resize(s.ids.size());
    if (!s.ids.empty()) memcpy(out->seen.data(), bytes + FF7RT_SCAN_SEEN_AT, s.ids.size() * 4);
    if (s.asked != 0) {
      uint32_t copies[3];
      memcpy(copies, bytes + FF7RT_SCAN_COPIES_AT, sizeof(copies));
      out->asked = s.asked;
      out->prop = copies[0] > s.environment;
      out->named = out->prop ? copies[2] != 0 : copies[0] != 0;
      out->all_copies = copies[1];
      out->copies.resize(std::min(copies[1], FF7RT_SCAN_MOST_COPIES));
      if (!out->copies.empty())
        memcpy(out->copies.data(), bytes + FF7RT_SCAN_COPIES_AT + 16, out->copies.size() * sizeof(Copy));
    }
    for (uint32_t i = 0; i < header[0]; ++i) {
      uint32_t at = 0, w[FF7RT_SCAN_CELL_BYTES / 4];
      memcpy(&at, bytes + FF7RT_SCAN_LIST_AT + size_t{i} * 4, 4);
      if (at >= FF7RT_SCAN_CELLS) continue;
      memcpy(w, bytes + FF7RT_SCAN_TABLE_AT + size_t{at} * FF7RT_SCAN_CELL_BYTES, sizeof(w));
      constexpr double kCd = 1 / FF7RT_SCAN_UNIT_CD;
      Cell c;
      const double lum = 0.2126 * w[2] + 0.7152 * w[3] + 0.0722 * w[4];
      if (!(lum > 0)) continue;
      for (int k = 0; k < 3; ++k) {
        // The cell's number is told to 512 m of the camera's.
        const auto here = static_cast<int32_t>(std::floor(s.camera[k] / static_cast<float>(FF7RT_SCAN_CELL)));
        const int32_t number = static_cast<int32_t>(w[0] >> (10 * k) & 1023u);
        const int32_t cell = here + (((number - here) & 1023) ^ 512) - 512;
        c.place[k] = static_cast<float>((cell + std::min(w[6 + k] / lum, 1.0)) * FF7RT_SCAN_CELL);
        c.cd[k] = static_cast<float>(w[2 + k] * kCd);
        c.facing[k] = static_cast<float>(static_cast<int32_t>(w[9 + k]) * kCd);
      }
      c.area = static_cast<float>(w[5] / FF7RT_SCAN_UNIT_AREA);
      out->cells.push_back(c);
    }
    return true;
  }
}

}  // namespace ff7rt::lamp_scan
