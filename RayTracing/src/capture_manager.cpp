// SPDX-License-Identifier: MIT

#include "capture_manager.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "accel.hpp"
#include "capture.hpp"
#include "compute.hpp"
#include "kDepthCheck.h"
#include "kDepthCheckClear.h"
#include "kGroupInstances.h"

namespace ff7rt::capture {
namespace {

int Index(PassKind kind) { return static_cast<int>(kind); }
constexpr int kC = static_cast<int>(PassKind::kCulling), kL = static_cast<int>(PassKind::kLod),
              kM = static_cast<int>(PassKind::kMeshlet), kB = static_cast<int>(PassKind::kBase);

// The arrays each chain kind copies (bit a; 0 = the control points, taken from the culling pass only).
uint32_t CopyMask(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling: return 0b1111;  // control points, primitive infos, mesh infos, resident mips
    case PassKind::kLod: return 0b110;       // LOD groups, hierarchy nodes
    case PassKind::kMeshlet: return 0b110;   // cull data, group indices
    default: return 0;
  }
}
constexpr uint32_t kMipsMask = 0b1000;

ID3D12Resource* MakeBuffer(ID3D12Device* device, D3D12_HEAP_TYPE type, uint64_t bytes, D3D12_RESOURCE_FLAGS flags,
                           D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = std::max<uint64_t>(bytes, 256);
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ID3D12Resource* r = nullptr;
  if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  return r;
}

ID3D12RootSignature* MakeRootSignature(ID3D12Device* device, const std::vector<D3D12_ROOT_PARAMETER1>& params,
                                       const char* name, std::string* error) {
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = static_cast<UINT>(params.size());
  desc.Desc_1_1.pParameters = params.data();
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string(name) + " root signature: " +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    compute::Release(message);
    return nullptr;
  }
  ID3D12RootSignature* root = nullptr;
  if (FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))))
    *error = std::string("CreateRootSignature (") + name + ") failed";
  blob->Release();
  return root;
}

D3D12_ROOT_PARAMETER1 RootBuffer(D3D12_ROOT_PARAMETER_TYPE type, UINT reg, UINT space,
                                 D3D12_ROOT_DESCRIPTOR_FLAGS flags) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = type;
  p.Descriptor.ShaderRegister = reg;
  p.Descriptor.RegisterSpace = space;
  p.Descriptor.Flags = flags;
  p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  return p;
}

D3D12_ROOT_PARAMETER1 RootConstants(UINT reg, UINT space, UINT count) {
  D3D12_ROOT_PARAMETER1 p = {};
  p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  p.Constants.ShaderRegister = reg;
  p.Constants.RegisterSpace = space;
  p.Constants.Num32BitValues = count;
  p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  return p;
}

D3D12_RESOURCE_STATES Native(ListWork::State s) {
  switch (s) {
    case ListWork::State::kUav: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case ListWork::State::kRead: return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kCopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    default: return D3D12_RESOURCE_STATE_COMMON;
  }
}

std::string Hex(uint64_t v) {
  char text[24];
  snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
  return text;
}

uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

constexpr uint32_t kRequestRegion = survey::kMaxRequests * survey::kRequestBytes;
constexpr uint32_t kTableHalf = 1u << 20;  // BLAS address tables per check
constexpr uint32_t kHeapSlots = 64;

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Allocator

bool Manager::Allocator::Allocate(uint32_t bytes, Range* range) {
  const uint32_t aligned = (bytes + 255) & ~255u;
  if (aligned < bytes) return false;
  if (aligned == 0) {
    *range = Range{0, 0};
    return true;
  }
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    if (it->bytes < aligned) continue;
    *range = Range{it->offset, aligned};
    it->offset += aligned;
    it->bytes -= aligned;
    if (it->bytes == 0) free_.erase(it);
    return true;
  }
  return false;
}

void Manager::Allocator::Insert(const Range& range) {
  auto it = std::lower_bound(free_.begin(), free_.end(), range.offset,
                             [](const Range& r, uint32_t offset) { return r.offset < offset; });
  it = free_.insert(it, range);
  if (it + 1 != free_.end() && it->offset + it->bytes == (it + 1)->offset) {
    it->bytes += (it + 1)->bytes;
    free_.erase(it + 1);
  }
  if (it != free_.begin() && (it - 1)->offset + (it - 1)->bytes == it->offset) {
    (it - 1)->bytes += it->bytes;
    free_.erase(it);
  }
}

void Manager::Allocator::Free(const Range& range, uint64_t frame) {
  if (range.bytes != 0) quarantine_.push_back({frame, range});
}

void Manager::Allocator::Tick(uint64_t frame) {
  for (auto it = quarantine_.begin(); it != quarantine_.end();) {
    if (frame - it->first < kQuarantineFrames) {
      ++it;
      continue;
    }
    Insert(it->second);
    it = quarantine_.erase(it);
  }
}

uint64_t Manager::Allocator::free_bytes() const {
  uint64_t n = 0;
  for (const Range& r : free_) n += r.bytes;
  return n;
}

// ---------------------------------------------------------------------------------------------------------------
// Setup

bool Manager::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  device_ = device;
  settings_ = settings;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5_)))) {
    *error = "no ID3D12Device5 (ray tracing)";
    return false;
  }
  if (!survey::Initialize(device, error) || !capture::Initialize(device, error)) return false;
  const auto mb = [](uint32_t m) { return static_cast<uint32_t>(std::min<uint64_t>(uint64_t{m} << 20, 4095u << 20)); };
  copies_bytes_ = mb(settings.copies_mb);
  work_bytes_ = mb(settings.work_mb);
  const uint32_t soup_bytes = mb(settings.soup_mb);
  soup_triangles_ = soup_bytes / 36;
  blas_bytes_ = mb(settings.blas_mb);
  scratch_bytes_ = mb(settings.scratch_mb);
  const auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  copies_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, copies_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  work_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, work_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  soup_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, soup_bytes, uav, D3D12_RESOURCE_STATE_COMMON);
  blas_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, blas_bytes_, uav,
                     D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  scratch_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scratch_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  instances_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{settings.max_instances} * 64, uav,
                          D3D12_RESOURCE_STATE_COMMON);
  survey_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSlots} * survey::kRecordStride, uav,
                       D3D12_RESOURCE_STATE_COMMON);
  readback_ = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSlots} * survey::kRecordStride,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  bulk_ = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kBulkBytes, D3D12_RESOURCE_FLAG_NONE,
                     D3D12_RESOURCE_STATE_COPY_DEST);
  upload_ = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSlots} * kRequestRegion, D3D12_RESOURCE_FLAG_NONE,
                       D3D12_RESOURCE_STATE_GENERIC_READ);
  tables_ = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, 2 * kTableHalf, D3D12_RESOURCE_FLAG_NONE,
                       D3D12_RESOURCE_STATE_GENERIC_READ);
  if (copies_ == nullptr || work_ == nullptr || soup_ == nullptr || blas_ == nullptr || scratch_ == nullptr ||
      instances_ == nullptr || survey_ == nullptr || readback_ == nullptr || bulk_ == nullptr || upload_ == nullptr ||
      tables_ == nullptr) {
    *error = "the capture's buffers could not be created";
    return false;
  }
  if (FAILED(readback_->Map(0, nullptr, reinterpret_cast<void**>(&readback_bytes_))) ||
      FAILED(bulk_->Map(0, nullptr, reinterpret_cast<void**>(&bulk_bytes_))) ||
      FAILED(upload_->Map(0, nullptr, reinterpret_cast<void**>(&upload_bytes_))) ||
      FAILED(tables_->Map(0, nullptr, reinterpret_cast<void**>(&tables_bytes_)))) {
    *error = "the capture's readback or upload buffers could not be mapped";
    return false;
  }
  // The TLAS, sized once for max_instances.
  const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_inputs =
      accel::TlasInputs(instances_->GetGPUVirtualAddress(), settings.max_instances);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
  device5_->GetRaytracingAccelerationStructurePrebuildInfo(&tlas_inputs, &info);
  tlas_size_ = info.ResultDataMaxSizeInBytes;
  tlas_scratch_size_ = info.ScratchDataSizeInBytes;
  tlas_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, tlas_size_, uav,
                     D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  tlas_scratch_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, tlas_scratch_size_, uav, D3D12_RESOURCE_STATE_COMMON);
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kHeapSlots,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (tlas_ == nullptr || tlas_scratch_ == nullptr ||
      FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_)))) {
    *error = "the TLAS or the check's descriptor heap could not be created";
    return false;
  }
  heap_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  // The instance pass (group_instances.hlsl) and the check (depth_check.hlsl).
  const auto srv_static = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const auto volatile_data = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  instance_root_ = MakeRootSignature(device,
                                     {RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, srv_static),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data),
                                      RootConstants(2, 0, 8)},
                                     "instances", error);
  D3D12_DESCRIPTOR_RANGE1 depth_range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
      D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0};
  D3D12_ROOT_PARAMETER1 depth_table = {};
  depth_table.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  depth_table.DescriptorTable.NumDescriptorRanges = 1;
  depth_table.DescriptorTable.pDescriptorRanges = &depth_range;
  depth_table.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  check_root_ = MakeRootSignature(device,
                                  {depth_table, RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data),
                                   RootConstants(0, 99, 8)},
                                  "check", error);
  instance_pso_ =
      compute::MakePipeline(device, instance_root_, kGroupInstances, sizeof(kGroupInstances), "instances", error);
  check_clear_ =
      compute::MakePipeline(device, check_root_, kDepthCheckClear, sizeof(kDepthCheckClear), "check clear", error);
  check_pso_ = compute::MakePipeline(device, check_root_, kDepthCheck, sizeof(kDepthCheck), "check", error);
  if (instance_pso_ == nullptr || check_clear_ == nullptr || check_pso_ == nullptr) return false;
  copies_alloc_.Reset(kStatusBytes, copies_bytes_ - kStatusBytes);
  work_alloc_.Reset(kStatusBytes, work_bytes_ - kStatusBytes);
  soup_alloc_.Reset(0, soup_triangles_);
  blas_alloc_.Reset(0, static_cast<uint32_t>(blas_bytes_));
  scratch_alloc_.Reset(0, static_cast<uint32_t>(scratch_bytes_));
  bulk_alloc_.Reset(0, kBulkBytes);
  slots_.assign(kSlots, Slot{});
  for (auto& w : wants_) w = true;  // survey everything in the first frame
  wants_[0] = false;
  return true;
}

void Manager::Shutdown() {
  std::lock_guard lock(mutex_);
  for (auto& [queue, q] : queues_) compute::Release(q.fence);
  queues_.clear();
  for (IUnknown* p : {static_cast<IUnknown*>(copies_), static_cast<IUnknown*>(work_), static_cast<IUnknown*>(soup_),
                      static_cast<IUnknown*>(blas_), static_cast<IUnknown*>(scratch_),
                      static_cast<IUnknown*>(instances_), static_cast<IUnknown*>(tlas_),
                      static_cast<IUnknown*>(tlas_scratch_), static_cast<IUnknown*>(survey_),
                      static_cast<IUnknown*>(readback_), static_cast<IUnknown*>(bulk_),
                      static_cast<IUnknown*>(upload_), static_cast<IUnknown*>(tables_), static_cast<IUnknown*>(heap_),
                      static_cast<IUnknown*>(instance_pso_), static_cast<IUnknown*>(instance_root_),
                      static_cast<IUnknown*>(check_pso_), static_cast<IUnknown*>(check_clear_),
                      static_cast<IUnknown*>(check_root_), static_cast<IUnknown*>(device5_)})
    compute::Release(p);
  copies_ = work_ = soup_ = blas_ = scratch_ = instances_ = tlas_ = tlas_scratch_ = survey_ = readback_ = bulk_ =
      upload_ = tables_ = nullptr;
  heap_ = nullptr;
  instance_pso_ = check_pso_ = check_clear_ = nullptr;
  instance_root_ = check_root_ = nullptr;
  device5_ = nullptr;
  readback_bytes_ = bulk_bytes_ = upload_bytes_ = tables_bytes_ = nullptr;
  groups_.clear();
  globals_.clear();
}

uint32_t Manager::AllocateSlot(Purpose purpose) {
  for (uint32_t i = 0; i < kSlots; ++i) {
    const uint32_t slot = (next_slot_ + i) % kSlots;
    if (slots_[slot].state != SlotState::kFree) continue;
    next_slot_ = (slot + 1) % kSlots;
    slots_[slot] = Slot{};
    slots_[slot].state = SlotState::kRecorded;
    slots_[slot].purpose = purpose;
    slots_[slot].frame = frame_;
    memset(readback_bytes_ + size_t{slot} * survey::kRecordStride, 0, survey::kRecordStride);  // not arrived = zeros
    return slot;
  }
  ++stats_.no_slot;
  return kSlots;
}

void Manager::Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state,
                  ListWork::State wanted) {
  if (*state == wanted) return;
  if (*state != ListWork::State::kCommon) compute::Transition(list, resource, Native(*state), Native(wanted));
  *state = wanted;  // from COMMON: promoted at its first use in this list
}

bool Manager::AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, const Range& source) {
  Range readback;
  if (source.bytes == 0 || !bulk_alloc_.Allocate(source.bytes, &readback)) return false;
  Bulk b;
  b.what = what;
  b.fingerprint = fingerprint;
  b.source_offset = source.offset;
  b.readback = {readback.offset, source.bytes};
  slots_[slot].bulk.push_back(b);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The group pipeline

void Manager::PlanCopy(Group& g, PassKind kind, uint32_t mask) {
  const int k = Index(kind);
  if (next_copy_status_ >= kStatusBytes / 4) {
    ++stats_.no_room;
    return;
  }
  CopyRequest r;
  Range ranges[5] = {};
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    const uint64_t bytes = uint64_t{g.counts[k][a]} * survey::DwordsPerElement(kind, a) * 4;
    if (bytes > copies_bytes_ || !copies_alloc_.Allocate(static_cast<uint32_t>(bytes), &ranges[a])) {
      for (uint32_t b = 0; b < a; ++b) copies_alloc_.Free(ranges[b], frame_);
      ++stats_.no_room;
      return;
    }
    r.destinations[a] = ranges[a].offset;
    r.counts[a] = g.counts[k][a];
  }
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    copies_alloc_.Free(g.copies[k][a], frame_);  // a copy this one replaces
    g.copies[k][a] = ranges[a];
  }
  r.mask = mask;
  r.status_word = 4 * next_copy_status_++;
  r.active = true;
  g.copy[k] = r;
}

void Manager::Restart(Group& g) {
  for (Range* r : {&g.runs, &g.entries, &g.mesh_triangles, &g.entry_offsets, &g.mesh_base}) {
    work_alloc_.Free(*r, frame_);
    *r = Range{};
  }
  soup_alloc_.Free(g.soup, frame_);
  g.soup = Range{};
  for (const Range& r : g.blas) blas_alloc_.Free(r, frame_);
  scratch_alloc_.Free(g.scratch, frame_);
  g.scratch = Range{};
  g.blas.clear();
  g.blas_addresses.clear();
  g.cut_recorded = g.cut_done = g.size_done = g.decode_done = g.blas_recorded = g.blas_done = false;
  g.size = survey::DecodeRequest{};
  g.decode = survey::DecodeRequest{};
  g.triangles.clear();
}

void Manager::Drop(Group& g) {
  Restart(g);
  for (int k = 0; k < kPassKinds; ++k)
    for (Range& r : g.copies[k]) {
      copies_alloc_.Free(r, frame_);
      r = Range{};
    }
  if (g.global != 0xFFFFFFFFu) {
    const auto it = globals_.find(g.global);
    if (it != globals_.end() && it->second == g.fingerprint) globals_.erase(it);
  }
  ++stats_.groups_dropped;
}

void Manager::Advance(Group& g) {
  const bool copied = g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
  if (!copied) return;
  if (g.cut_done && g.size.mode == 0 && !g.size_done) {
    const uint32_t meshes = g.counts[kC][2], entries = std::max<uint32_t>(g.cut_counters[0], 1);
    Range triangles, offsets;
    if (next_work_status_ >= kStatusBytes / 4 || !work_alloc_.Allocate(4 * std::max<uint32_t>(meshes, 1), &triangles)) {
      ++stats_.no_room;
      return;
    }
    if (!work_alloc_.Allocate(4 * entries, &offsets)) {
      work_alloc_.Free(triangles, frame_);
      ++stats_.no_room;
      return;
    }
    g.mesh_triangles = triangles;
    g.entry_offsets = offsets;
    g.size.fingerprint = g.fingerprint;
    g.size.mode = 1;
    g.size.status_word = 4 * next_work_status_++;
    g.size.runs = g.runs.offset;
    g.size.entries = g.entries.offset;
    g.size.mesh_triangles = g.mesh_triangles.offset;
    g.size.entry_offsets = g.entry_offsets.offset;
    g.size.mesh_count = meshes;
    g.size.entry_count = g.cut_counters[0];
  }
  if (g.size_done && g.decode.mode == 0 && !g.decode_done) {
    uint64_t total = 0;
    for (const uint32_t t : g.triangles) total += t;
    if (total == 0) {  // nothing to decode or build
      g.decode_done = g.blas_recorded = g.blas_done = true;
      return;
    }
    Range soup, base;
    if (total > soup_triangles_ || next_work_status_ >= kStatusBytes / 4 ||
        !soup_alloc_.Allocate(static_cast<uint32_t>(total), &soup)) {
      ++stats_.no_room;
      return;
    }
    if (!work_alloc_.Allocate(4 * std::max<uint32_t>(g.size.mesh_count, 1), &base)) {
      soup_alloc_.Free(soup, frame_);
      ++stats_.no_room;
      return;
    }
    g.soup = soup;
    g.mesh_base = base;
    g.decode = g.size;
    g.decode.mode = 2;
    g.decode.status_word = 4 * next_work_status_++;
    g.decode.mesh_base = g.mesh_base.offset;
    g.decode.soup_first = g.soup.offset;
    g.decode.soup_triangles = static_cast<uint32_t>(total);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Recording

bool Manager::AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game) {
  std::lock_guard lock(mutex_);
  const int k = Index(game.kind);
  if (readback_bytes_ == nullptr || !wants_[k]) return false;
  const uint32_t slot = AllocateSlot(Purpose::kSurvey);
  if (slot == kSlots) return false;
  Slot& s = slots_[slot];
  s.kind = game.kind;
  uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
  for (auto& [fp, g] : groups_) {
    CopyRequest& r = g.copy[k];
    if (!r.active || r.done || s.requests.size() == survey::kMaxRequests) continue;
    survey::WriteRequest(requests + s.requests.size() * survey::kRequestBytes, fp, r.mask, r.status_word,
                         r.destinations, r.counts);
    s.requests.push_back({fp, r.status_word});
  }
  Use(list, survey_, &work->survey, ListWork::State::kUav);
  Use(list, copies_, &work->copies, ListWork::State::kUav);
  survey::Outputs out;
  out.survey = survey_->GetGPUVirtualAddress();
  out.survey_offset = slot * survey::kRecordStride;
  out.arena = copies_->GetGPUVirtualAddress();
  out.arena_bytes = copies_bytes_;
  out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
  out.request_count = static_cast<uint32_t>(s.requests.size());
  survey::Record(list, game, out);
  work->records.push_back(slot);
  ++stats_.surveys[k];
  stats_.requests_sent += s.requests.size();
  return true;
}

void Manager::AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                             const DepthInfo& depth) {
  if (work->bases.size() < 32) work->bases.push_back({game, heap});
  if (depth.depth != nullptr) {
    work->depth = depth;
    work->depth_touched = false;
  }
}

void Manager::RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work) {
  CutInputs in;
  in.mesh_count = g.counts[kC][2];
  in.mip_count = g.counts[kC][3];
  in.node_count = g.counts[kL][2];
  in.lod_group_count = g.counts[kL][1];
  in.index_count = g.counts[kM][2];
  in.meshlet_count = g.counts[kM][1];
  const uint32_t capacity = std::max<uint32_t>(in.meshlet_count, 1);
  if (g.runs.bytes == 0) {
    Range runs, entries;
    if (!work_alloc_.Allocate(16 * std::max<uint32_t>(in.mesh_count, 1), &runs)) {
      ++stats_.no_room;
      return;
    }
    if (!work_alloc_.Allocate(8 * capacity, &entries)) {
      work_alloc_.Free(runs, frame_);
      ++stats_.no_room;
      return;
    }
    g.runs = runs;
    g.entries = entries;
  }
  const uint32_t slot = AllocateSlot(Purpose::kCut);
  if (slot == kSlots) return;
  Use(list, survey_, &work->survey, ListWork::State::kUav);
  Use(list, copies_, &work->copies, ListWork::State::kRead);
  Use(list, work_, &work->work, ListWork::State::kUav);
  const D3D12_GPU_VIRTUAL_ADDRESS copies = copies_->GetGPUVirtualAddress(), w = work_->GetGPUVirtualAddress();
  in.mesh_infos = copies + g.copies[kC][2].offset;
  in.current_mips = copies + g.copies[kC][3].offset;
  in.nodes = copies + g.copies[kL][2].offset;
  in.lod_groups = copies + g.copies[kL][1].offset;
  in.group_indices = copies + g.copies[kM][2].offset;
  in.cull_data = copies + g.copies[kM][1].offset;
  CutOutputs out;
  out.meshes = w + g.runs.offset;
  out.meshlets = w + g.entries.offset;
  out.counters = survey_->GetGPUVirtualAddress() + uint64_t{slot} * survey::kRecordStride + 64;
  out.capacity = capacity;
  out.marker = 0xC0700000u | slot;
  capture::RecordCut(list, in, out);
  slots_[slot].fingerprint = g.fingerprint;
  work->records.push_back(slot);
  g.cut_recorded = true;
  ++stats_.cuts_recorded;
}

void Manager::RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work) {
  struct Build {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    std::vector<accel::SoupGeometry> geometries;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
  };
  std::vector<Build> builds;
  std::vector<uint64_t> built;
  const D3D12_GPU_VIRTUAL_ADDRESS soup = soup_->GetGPUVirtualAddress();
  for (auto& [fp, g] : groups_) {
    if (!g.decode_done || !g.prefabs_known || g.blas_recorded || g.soup.bytes == 0) continue;
    std::vector<uint32_t> base(g.triangles.size());
    uint32_t total = 0;
    for (size_t m = 0; m < g.triangles.size(); ++m) {
      base[m] = total;
      total += g.triangles[m];
    }
    // Per prefab its meshes [first, last] (inclusive, as the culling pass walks them) with triangles.
    std::vector<Build> group_builds(g.prefabs.size());
    std::vector<D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO> infos(g.prefabs.size());
    uint64_t scratch_total = 0;
    for (size_t p = 0; p < g.prefabs.size(); ++p) {
      const auto [first, last] = g.prefabs[p];
      for (uint32_t m = first; m <= last && m < g.triangles.size(); ++m)
        if (g.triangles[m] != 0)
          group_builds[p].geometries.push_back({soup + (uint64_t{g.soup.offset} + base[m]) * 36, g.triangles[m]});
      if (group_builds[p].geometries.empty()) continue;
      group_builds[p].desc.Inputs = accel::BlasInputs(group_builds[p].geometries, &group_builds[p].descs);
      device5_->GetRaytracingAccelerationStructurePrebuildInfo(&group_builds[p].desc.Inputs, &infos[p]);
      scratch_total += (infos[p].ScratchDataSizeInBytes + 255) & ~uint64_t{255};
    }
    Range scratch;
    if (scratch_total > scratch_bytes_ || !scratch_alloc_.Allocate(static_cast<uint32_t>(scratch_total), &scratch)) {
      ++stats_.no_room;
      continue;  // retried at the next close, when scratch is free again
    }
    g.blas.assign(g.prefabs.size(), Range{});
    g.blas_addresses.assign(g.prefabs.size(), 0);
    bool room = true;
    uint64_t scratch_at = scratch.offset;
    for (size_t p = 0; p < g.prefabs.size() && room; ++p) {
      if (group_builds[p].geometries.empty()) continue;
      const uint64_t bytes = infos[p].ResultDataMaxSizeInBytes;
      if (bytes > blas_bytes_ || !blas_alloc_.Allocate(static_cast<uint32_t>(bytes), &g.blas[p])) {
        room = false;
        break;
      }
      g.blas_addresses[p] = blas_->GetGPUVirtualAddress() + g.blas[p].offset;
      group_builds[p].desc.DestAccelerationStructureData = g.blas_addresses[p];
      group_builds[p].desc.ScratchAccelerationStructureData = scratch_->GetGPUVirtualAddress() + scratch_at;
      scratch_at += (infos[p].ScratchDataSizeInBytes + 255) & ~uint64_t{255};
    }
    if (!room) {
      for (const Range& r : g.blas) blas_alloc_.Free(r, frame_);
      g.blas.clear();
      g.blas_addresses.clear();
      scratch_alloc_.Free(scratch, frame_);
      ++stats_.no_room;
      continue;
    }
    g.scratch = scratch;
    for (Build& b : group_builds)
      if (!b.geometries.empty()) builds.push_back(std::move(b));
    built.push_back(fp);
  }
  if (built.empty()) return;
  const uint32_t slot = AllocateSlot(Purpose::kBlas);
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (slot == kSlots || FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) {
    // No record to learn when they are done (or no list to build on): try again at the next close.
    if (slot != kSlots) slots_[slot].state = SlotState::kFree;
    for (const uint64_t fp : built) {
      Group& g = groups_[fp];
      for (const Range& r : g.blas) blas_alloc_.Free(r, frame_);
      scratch_alloc_.Free(g.scratch, frame_);
      g.blas.clear();
      g.blas_addresses.clear();
      g.scratch = Range{};
    }
    return;
  }
  Use(list, soup_, &work->soup, ListWork::State::kRead);
  for (Build& b : builds) {
    b.desc.Inputs.pGeometryDescs = b.descs.data();  // the vector moved
    list4->BuildRaytracingAccelerationStructure(&b.desc, 0, nullptr);
  }
  list4->Release();
  compute::UavBarrier(list);  // the BLASes, before a TLAS build reads them
  slots_[slot].blas_groups = built;
  work->records.push_back(slot);
  for (const uint64_t fp : built) groups_[fp].blas_recorded = true;
  stats_.blas_built += builds.size();
}

void Manager::RecordCheck(ID3D12GraphicsCommandList* list, ListWork* work) {
  // Every group with BLASes, an origin and its control points.
  struct Item {
    const Group* g;
    uint32_t first_instance, table_offset;
  };
  std::vector<Item> items;
  uint32_t instances = 0, table_bytes = 0;
  for (auto& [fp, g] : groups_) {
    if (!g.blas_done || !g.has_origin || g.copies[kC][0].bytes == 0 || g.blas_addresses.empty()) continue;
    const uint32_t cps = g.counts[kC][0];
    const uint32_t table = static_cast<uint32_t>(g.blas_addresses.size() * 8);
    if (instances + cps > settings_.max_instances || table_bytes + table > kTableHalf) continue;
    items.push_back({&g, instances, table_bytes});
    instances += cps;
    table_bytes += (table + 255) & ~255u;
  }
  if (items.empty()) return;
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) return;
  const D3D12_RESOURCE_DESC depth_desc = work->depth.depth->GetDesc();
  const uint32_t step = std::max<uint32_t>(settings_.check_step, 1);
  const uint32_t samples_x = static_cast<uint32_t>((depth_desc.Width + step - 1) / step);
  const uint32_t samples_y = (depth_desc.Height + step - 1) / step;
  Range image;
  if (settings_.check_image && !work_alloc_.Allocate(samples_x * samples_y * 8, &image)) image = Range{};
  const uint32_t slot = AllocateSlot(Purpose::kCheck);
  if (slot == kSlots) {
    work_alloc_.Free(image, frame_);
    list4->Release();
    return;
  }
  // The BLAS tables, in the half the previous check did not use.
  tables_half_ ^= 1;
  uint8_t* tables = tables_bytes_ + size_t{tables_half_} * kTableHalf;
  for (const Item& it : items)
    memcpy(tables + it.table_offset, it.g->blas_addresses.data(), it.g->blas_addresses.size() * 8);
  const D3D12_GPU_VIRTUAL_ADDRESS tables_va = tables_->GetGPUVirtualAddress() + uint64_t{tables_half_} * kTableHalf;
  // Instances.
  Use(list, copies_, &work->copies, ListWork::State::kRead);
  Use(list, instances_, &work->instances, ListWork::State::kUav);
  list->SetComputeRootSignature(instance_root_);
  list->SetPipelineState(instance_pso_);
  list->SetComputeRootUnorderedAccessView(2, instances_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(3, work->depth.globals);
  list->SetComputeRootConstantBufferView(4, work->depth.view);
  for (const Item& it : items) {
    const Group& g = *it.g;
    list->SetComputeRootShaderResourceView(0, copies_->GetGPUVirtualAddress() + g.copies[kC][0].offset);
    list->SetComputeRootShaderResourceView(1, tables_va + it.table_offset);
    const uint32_t constants[8] = {g.counts[kC][0],    static_cast<uint32_t>(g.blas_addresses.size()),
                                   it.first_instance,  settings_.max_instances,
                                   Bits(g.origin[0]),  Bits(g.origin[1]),
                                   Bits(g.origin[2]),  it.first_instance};
    list->SetComputeRoot32BitConstants(5, 8, constants, 0);
    list->Dispatch((g.counts[kC][0] + 63) / 64, 1, 1);
  }
  Use(list, instances_, &work->instances, ListWork::State::kRead);
  // The TLAS.
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
  desc.DestAccelerationStructureData = tlas_->GetGPUVirtualAddress();
  desc.Inputs = accel::TlasInputs(instances_->GetGPUVirtualAddress(), instances);
  desc.ScratchAccelerationStructureData = tlas_scratch_->GetGPUVirtualAddress();
  list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
  list4->Release();
  compute::UavBarrier(list);  // the TLAS, before the rays
  // The rays: the depth's SRV in our heap (a new slot each time: an earlier check may still be reading the last one).
  const uint32_t heap_slot = heap_next_++ % kHeapSlots;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
  cpu.ptr += size_t{heap_slot} * heap_increment_;
  D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart();
  gpu.ptr += uint64_t{heap_slot} * heap_increment_;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
  srv.Format = work->depth.srv_format;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  srv.Texture2D.PlaneSlice = 0;
  device_->CreateShaderResourceView(work->depth.depth, &srv, cpu);
  ID3D12DescriptorHeap* heaps[] = {heap_};
  list->SetDescriptorHeaps(1, heaps);
  Use(list, survey_, &work->survey, ListWork::State::kUav);
  Use(list, work_, &work->work, ListWork::State::kUav);
  list->SetComputeRootSignature(check_root_);
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootShaderResourceView(1, tlas_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(2, survey_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(3, work_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(4, work->depth.view);
  const uint32_t constants[8] = {slot * survey::kRecordStride + 64,
                                 image.bytes != 0 ? image.offset : 0xFFFFFFFFu,
                                 step,
                                 samples_x,
                                 samples_y,
                                 0xC4EC0000u | slot,
                                 0,
                                 0};
  list->SetComputeRoot32BitConstants(5, 8, constants, 0);
  list->SetPipelineState(check_clear_);
  list->Dispatch(2, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(check_pso_);
  list->Dispatch((samples_x + 7) / 8, (samples_y + 7) / 8, 1);
  compute::UavBarrier(list);
  Slot& s = slots_[slot];
  s.check_groups = static_cast<uint32_t>(items.size());
  s.check_instances = instances;
  s.samples_x = samples_x;
  s.samples_y = samples_y;
  if (image.bytes != 0) {
    AddBulk(slot, Bulk::What::kImage, 0, image);
    work_alloc_.Free(image, frame_);  // reused after the quarantine; its readback copy comes first in this list
  }
  work->records.push_back(slot);
  check_recorded_ = true;
  check_wanted_ = false;
}

void Manager::AtClose(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (readback_bytes_ == nullptr) return;
  // 1. The base pass surveys, with the size and decode requests pending.
  ID3D12DescriptorHeap* bound = nullptr;
  for (const ListWork::Base& base : work->bases) {
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) break;
    Slot& s = slots_[slot];
    s.kind = PassKind::kBase;
    uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
    uint32_t max_meshes = 0, max_entries = 0;
    for (auto& [fp, g] : groups_) {
      const survey::DecodeRequest* r = g.size.mode == 1 && !g.size_done       ? &g.size
                                       : g.decode.mode == 2 && !g.decode_done ? &g.decode
                                                                              : nullptr;
      if (r == nullptr || s.requests.size() == survey::kMaxRequests) continue;
      // A size goes in only with the read of its triangle counts (read in the same list, after it).
      if (r->mode == 1 && !AddBulk(slot, Bulk::What::kTriangles, fp, {g.mesh_triangles.offset, 4 * r->mesh_count}))
        continue;
      survey::WriteDecodeRequest(requests + s.requests.size() * survey::kRequestBytes, *r);
      s.requests.push_back({fp, r->status_word});
      if (r->mode == 1)
        max_meshes = std::max(max_meshes, r->mesh_count);
      else
        max_entries = std::max(max_entries, r->entry_count);
    }
    if (base.heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {base.heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = base.heap;
    }
    Use(list, survey_, &work->survey, ListWork::State::kUav);
    Use(list, work_, &work->work, ListWork::State::kUav);
    if (!s.requests.empty()) Use(list, soup_, &work->soup, ListWork::State::kUav);
    survey::Outputs out;
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = work_->GetGPUVirtualAddress();
    out.arena_bytes = work_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
    out.request_count = static_cast<uint32_t>(s.requests.size());
    if (!s.requests.empty()) {
      out.soup = soup_->GetGPUVirtualAddress();
      out.soup_triangles = soup_triangles_;
      out.max_meshes = max_meshes;
      out.max_entries = max_entries;
    }
    survey::Record(list, base.game, out);
    work->records.push_back(slot);
    ++stats_.surveys[kB];
  }
  // 2. Cuts due; prefab reads due.
  uint32_t read_slot = kSlots;
  for (auto& [fp, g] : groups_) {
    const bool copied = g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
    if (copied && !g.cut_recorded && !g.cut_done) RecordCut(list, g, work);
    if (g.copy[kC].done && !g.prefabs_requested && g.copies[kC][1].bytes != 0) {
      if (read_slot == kSlots) {
        read_slot = AllocateSlot(Purpose::kSurvey);  // a record with no survey: kind none
        if (read_slot == kSlots) continue;
        work->records.push_back(read_slot);
      }
      if (AddBulk(read_slot, Bulk::What::kPrefabs, fp,
                  {g.copies[kC][1].offset, g.counts[kC][1] * 144}))
        g.prefabs_requested = true;
    }
  }
  // 3. BLAS builds due; 4. the check.
  RecordBlas(list, work);
  if (check_wanted_ && !check_recorded_ && work->depth.depth != nullptr && work->depth.view != 0 &&
      work->depth.globals != 0) {
    if (work->depth_touched)
      ++stats_.check_skipped_touched;
    else
      RecordCheck(list, work);
  }
  work->bases.clear();
  if (work->records.empty()) return;
  // 5. Readbacks: the records, then the range reads.
  Use(list, survey_, &work->survey, ListWork::State::kCopySource);
  for (const uint32_t slot : work->records)
    list->CopyBufferRegion(readback_, uint64_t{slot} * survey::kRecordStride, survey_,
                           uint64_t{slot} * survey::kRecordStride, survey::kRecordBytes);
  for (const uint32_t slot : work->records) {
    for (const Bulk& b : slots_[slot].bulk) {
      const bool from_copies = b.what == Bulk::What::kPrefabs;
      ID3D12Resource* source = from_copies ? copies_ : work_;
      Use(list, source, from_copies ? &work->copies : &work->work, ListWork::State::kCopySource);
      list->CopyBufferRegion(bulk_, b.readback.offset, source, b.source_offset, b.readback.bytes);
    }
  }
}

void Manager::AtExecute(ID3D12CommandQueue* queue, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (!work->records.empty()) {
    Queue& q = queues_[queue];
    if (q.fence == nullptr && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence)))) {
      for (const uint32_t slot : work->records) slots_[slot].state = SlotState::kFree;
    } else {
      for (const uint32_t slot : work->records) {
        slots_[slot].state = SlotState::kSubmitted;
        slots_[slot].queue = queue;
        q.submitted.push_back(slot);
      }
    }
  }
  work->Clear();
}

void Manager::AtReset(ListWork* work) {
  std::lock_guard lock(mutex_);
  for (const uint32_t slot : work->records) {
    Slot& s = slots_[slot];
    if (s.state != SlotState::kRecorded) continue;
    // Work that will not run: record it again later.
    if (s.purpose == Purpose::kCut) {
      const auto it = groups_.find(s.fingerprint);
      if (it != groups_.end() && !it->second.cut_done) it->second.cut_recorded = false;
    } else if (s.purpose == Purpose::kBlas) {
      for (const uint64_t fp : s.blas_groups) {
        const auto it = groups_.find(fp);
        if (it == groups_.end() || it->second.blas_done) continue;
        Group& g = it->second;
        for (const Range& r : g.blas) blas_alloc_.Free(r, frame_);
        scratch_alloc_.Free(g.scratch, frame_);
        g.blas.clear();
        g.blas_addresses.clear();
        g.scratch = Range{};
        g.blas_recorded = false;
      }
    } else if (s.purpose == Purpose::kCheck) {
      check_recorded_ = false;
    }
    for (const Bulk& b : s.bulk) {
      bulk_alloc_.Free(b.readback, frame_);
      if (b.what == Bulk::What::kPrefabs) {
        const auto it = groups_.find(b.fingerprint);
        if (it != groups_.end() && !it->second.prefabs_known) it->second.prefabs_requested = false;
      }
    }
    s.state = SlotState::kFree;
  }
  work->Clear();
}

// ---------------------------------------------------------------------------------------------------------------
// Readbacks

void Manager::ProcessSurvey(Slot& s, const survey::SurveyRecord& record) {
  const int k = Index(s.kind);
  for (uint32_t e = 0; e < survey::kElements; ++e) {
    const survey::ElementInfo& info = record.elements[e];
    if (!info.referenced || info.fingerprint == 0) continue;
    auto [it, inserted] = groups_.try_emplace(info.fingerprint);
    Group& g = it->second;
    if (inserted) {
      g.fingerprint = info.fingerprint;
      g.first_frame = frame_;
      ++stats_.groups_new;
    }
    g.last_frame = frame_;
    g.replaced_frame = 0;
    const uint32_t arrays = survey::ArrayCount(s.kind);
    bool changed = false;
    for (uint32_t a = 0; a <= arrays; ++a) changed |= g.seen[k] && g.counts[k][a] != info.count[a];
    if (changed) {
      notes_.push_back("Group " + Hex(g.fingerprint) + " changed its " + PassName(s.kind) + " arrays: copied again.");
      for (Range& r : g.copies[k]) {
        copies_alloc_.Free(r, frame_);
        r = Range{};
      }
      g.copy[k] = CopyRequest{};
      Restart(g);
    }
    for (uint32_t a = 0; a <= arrays; ++a) g.counts[k][a] = info.count[a];
    g.seen[k] = true;
    // The global slot: the group seen there before it has been replaced.
    uint32_t global = 0xFFFFFFFFu;
    if (s.kind == PassKind::kBase) {
      memcpy(g.origin, info.origin, sizeof(g.origin));
      g.has_origin = true;
      global = record.group_base + e;
    } else if (s.kind == PassKind::kMeshlet) {
      global = record.group_base + e;
    }
    if (global != 0xFFFFFFFFu) {
      uint64_t& owner = globals_[global];
      if (owner != 0 && owner != g.fingerprint) {
        const auto before = groups_.find(owner);
        if (before != groups_.end() && before->second.replaced_frame == 0) before->second.replaced_frame = frame_;
      }
      owner = g.fingerprint;
      g.global = global;
    }
    if (s.kind == PassKind::kCulling) {
      g.mips_hash = info.mips_hash;
      // The resident mips changed since the copy: copy them again and start over below the copies.
      const bool copying = g.copy[kC].active && !g.copy[kC].done;
      if (g.copy[kC].done && g.copied_mips_hash != info.mips_hash && !copying) {
        PlanCopy(g, PassKind::kCulling, kMipsMask);
        if (g.copy[kC].active && !g.copy[kC].done) {
          g.copied_mips_hash = info.mips_hash;  // what the new copy will hold
          Restart(g);
          ++stats_.mips_recopies;
        }
      }
    }
    if (CopyMask(s.kind) != 0 && !g.copy[k].active && !g.copy[k].done) {
      PlanCopy(g, s.kind, CopyMask(s.kind));
      if (s.kind == PassKind::kCulling) g.copied_mips_hash = info.mips_hash;
    }
  }
  for (size_t i = 0; i < s.requests.size(); ++i) {
    const auto it = groups_.find(s.requests[i].first);
    if (it == groups_.end()) continue;
    Group& g = it->second;
    const uint32_t status = record.request_status[i];
    if (s.kind != PassKind::kBase) {
      CopyRequest& r = g.copy[k];
      if (r.status_word != s.requests[i].second || !r.active) continue;  // an earlier request of this group
      if (status == survey::kCopied || status == survey::kAlreadyDone) {
        if (!r.done) ++stats_.copies_done;
        r.done = true;
      } else if (status == survey::kSizesDiffer) {
        ++stats_.sizes_differ;
      } else if (status == survey::kOutOfArena) {
        ++stats_.out_of_range;
        r.active = false;
      }
      continue;
    }
    // Base pass: size or decode requests (1 ran here, 3 done before in another list, 4 a range out of bounds). Base
    // pass lists all run on the direct queue, so work done before is complete for what this list reads after it.
    if (status == 4) ++stats_.out_of_range;
    if (g.decode.mode == 2 && g.decode.status_word == s.requests[i].second && (status == 1 || status == 3) &&
        !g.decode_done) {
      g.decode_done = true;
      memcpy(g.decode_counters, record.request_counters[i], sizeof(g.decode_counters));
      ++stats_.decodes_done;
      char line[256];
      snprintf(line, sizeof(line),
               "Group %s decoded: %u triangles stored, %u inactive or dropped, %u entries and %u meshes skipped.",
               Hex(g.fingerprint).c_str(), g.decode_counters[2], g.decode_counters[1], g.decode_counters[0],
               g.decode_counters[3]);
      notes_.push_back(line);
    }
  }
}

void Manager::Process(uint32_t slot) {
  Slot& s = slots_[slot];
  const uint8_t* bytes = readback_bytes_ + size_t{slot} * survey::kRecordStride;
  ++stats_.processed;
  survey::SurveyRecord record;
  bool record_ok = false;
  if (s.purpose == Purpose::kSurvey && s.kind != PassKind::kNone) {
    record_ok = survey::Parse(bytes, static_cast<uint32_t>(s.requests.size()), &record) && record.kind == s.kind;
    if (record_ok)
      ProcessSurvey(s, record);
    else
      ++stats_.stale;
  } else if (s.purpose == Purpose::kCut) {
    const auto it = groups_.find(s.fingerprint);
    if (it != groups_.end() && it->second.cut_recorded && !it->second.cut_done) {
      Group& g = it->second;
      uint32_t counters[5];
      memcpy(counters, bytes + 64, sizeof(counters));
      if (counters[4] != (0xC0700000u | slot)) {
        ++stats_.stale;
        g.cut_recorded = false;  // record it again
      } else {
        memcpy(g.cut_counters, counters, 16);
        g.cut_done = true;
        ++stats_.cuts_done;
        char line[256];
        snprintf(line, sizeof(line),
                 "Group %s cut: %u meshes, %u meshlets (meshes that did not fit %u, with a bad reference %u, deepest "
                 "stack %u).",
                 Hex(g.fingerprint).c_str(), g.counts[kC][2], counters[0], counters[1], counters[2], counters[3]);
        notes_.push_back(line);
      }
    }
  } else if (s.purpose == Purpose::kBlas) {
    for (const uint64_t fp : s.blas_groups) {
      const auto it = groups_.find(fp);
      if (it == groups_.end() || !it->second.blas_recorded || it->second.blas_done) continue;
      Group& g = it->second;
      g.blas_done = true;
      scratch_alloc_.Free(g.scratch, frame_);
      g.scratch = Range{};
      uint64_t bytes_used = 0;
      uint32_t prefabs_built = 0;
      for (const Range& r : g.blas) {
        bytes_used += r.bytes;
        prefabs_built += r.bytes != 0;
      }
      char line[256];
      snprintf(line, sizeof(line), "Group %s: %u of %zu prefabs have a BLAS (%.1f MB).", Hex(fp).c_str(),
               prefabs_built, g.prefabs.size(), bytes_used / 1048576.0);
      notes_.push_back(line);
    }
  } else if (s.purpose == Purpose::kCheck) {
    check_recorded_ = false;
    uint32_t w[8 + 64];
    memcpy(w, bytes + 64, sizeof(w));
    if (w[0] != (0xC4EC0000u | slot)) {
      ++stats_.stale;
    } else {
      CheckResult c;
      c.frame = s.frame;
      c.samples = w[1];
      c.sky_both = w[2];
      c.sky_ours_hit = w[3];
      c.game_hit_ours_missed = w[4];
      c.within = w[5];
      c.farther = w[6];
      c.nearer = w[7];
      memcpy(c.bins, w + 8, sizeof(c.bins));
      c.samples_x = s.samples_x;
      c.samples_y = s.samples_y;
      c.groups = s.check_groups;
      c.instances = s.check_instances;
      for (const Bulk& b : s.bulk)
        if (b.what == Bulk::What::kImage) {
          c.image.resize(b.readback.bytes / 4);
          memcpy(c.image.data(), bulk_bytes_ + b.readback.offset, b.readback.bytes);
        }
      ++stats_.checks;
      // The median |difference| among the hits, by bins.
      const uint32_t hits = c.within + c.farther + c.nearer;
      uint32_t seen = 0;
      int median_bin = -1;
      for (int b = 0; b < 64 && hits != 0; ++b) {
        seen += c.bins[b];
        if (seen * 2 >= hits) {
          median_bin = b;
          break;
        }
      }
      const uint32_t surface = hits + c.game_hit_ours_missed;
      const std::string median = median_bin < 0    ? "none"
                                 : median_bin == 0 ? "below 2^-23"
                                                   : "between 2^" + std::to_string(median_bin - 24) + " and 2^" +
                                                         std::to_string(median_bin - 23);
      char line[640];
      snprintf(line, sizeof(line),
               "Check: %u groups, %u instances; %u samples. Where the game shows sky: %u, ours hit there %u. Where it "
               "shows a surface (%u): ours within 1%% %u (%.1f%%), farther %u (%.1f%%), nearer %u (%.2f%%), no hit "
               "%u (%.1f%%); median |difference| %s.",
               c.groups, c.instances, c.samples, c.sky_both + c.sky_ours_hit, c.sky_ours_hit, surface, c.within,
               surface ? 100.0 * c.within / surface : 0.0, c.farther, surface ? 100.0 * c.farther / surface : 0.0,
               c.nearer, surface ? 100.0 * c.nearer / surface : 0.0, c.game_hit_ours_missed,
               surface ? 100.0 * c.game_hit_ours_missed / surface : 0.0, median.c_str());
      notes_.push_back(line);
      checks_.push_back(std::move(c));
    }
  }
  // Range reads.
  for (const Bulk& b : s.bulk) {
    const auto it = groups_.find(b.fingerprint);
    if (b.what == Bulk::What::kTriangles && it != groups_.end() && record_ok) {
      Group& g = it->second;
      // From a record whose size request ran in this list or before it (status 1 or 3).
      for (size_t i = 0; i < s.requests.size(); ++i) {
        if (s.requests[i].first != b.fingerprint ||
            (record.request_status[i] != 1 && record.request_status[i] != 3))
          continue;
        if (g.size.mode != 1 || g.size_done || g.size.status_word != s.requests[i].second ||
            g.mesh_triangles.offset != b.source_offset)
          break;
        g.triangles.assign(g.size.mesh_count, 0);
        memcpy(g.triangles.data(), bulk_bytes_ + b.readback.offset, size_t{g.size.mesh_count} * 4);
        g.size_done = true;
        ++stats_.sizes_done;
        break;
      }
    } else if (b.what == Bulk::What::kPrefabs && it != groups_.end()) {
      Group& g = it->second;
      if (g.copies[kC][1].offset == b.source_offset && !g.prefabs_known) {
        const uint32_t n = b.readback.bytes / 144;
        g.prefabs.resize(n);
        for (uint32_t p = 0; p < n; ++p) {
          int32_t first_last[2];
          memcpy(first_last, bulk_bytes_ + b.readback.offset + size_t{p} * 144, 8);
          g.prefabs[p] = first_last[0] <= first_last[1] && first_last[0] >= 0
                             ? std::pair<uint32_t, uint32_t>{static_cast<uint32_t>(first_last[0]),
                                                             static_cast<uint32_t>(first_last[1])}
                             : std::pair<uint32_t, uint32_t>{1, 0};  // empty
        }
        g.prefabs_known = true;
      } else if (!g.prefabs_known) {
        g.prefabs_requested = false;  // the copy moved: read it again
      }
    }
    bulk_alloc_.Free(b.readback, frame_);
  }
  for (auto& [fp, g] : groups_) Advance(g);
}

void Manager::UpdateWants() {
  const bool everything = settings_.survey_every != 0 && frame_ % settings_.survey_every == 0;
  bool pending[kPassKinds] = {};
  for (auto& [fp, g] : groups_) {
    for (int k = 1; k < kPassKinds; ++k) pending[k] |= g.copy[k].active && !g.copy[k].done;
    const bool copied = g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
    // Work for a base pass list's close: decode requests, cuts, prefab reads and BLAS builds due.
    pending[kB] |= (g.size.mode == 1 && !g.size_done) || (g.decode.mode == 2 && !g.decode_done) ||
                   (copied && !g.cut_recorded && !g.cut_done) || (g.copy[kC].done && !g.prefabs_requested) ||
                   (g.decode_done && g.prefabs_known && !g.blas_recorded);
  }
  for (int k = 1; k < kPassKinds; ++k) wants_[k] = everything || pending[k];
  wants_[kB] = wants_[kB] || (check_wanted_ && !check_recorded_);  // the check needs a base pass close with its depth
}

void Manager::AtPresent() {
  std::unique_lock lock(mutex_);
  if (readback_bytes_ == nullptr) return;
  ++frame_;
  for (auto& [queue, q] : queues_) {
    if (q.submitted.empty()) continue;
    ++q.value;
    queue->Signal(q.fence, q.value);
    for (const uint32_t slot : q.submitted) {
      slots_[slot].state = SlotState::kInFlight;
      slots_[slot].fence_value = q.value;
    }
    q.submitted.clear();
  }
  std::vector<uint32_t> lost;
  for (uint32_t i = 0; i < kSlots; ++i) {
    Slot& s = slots_[i];
    if (s.state == SlotState::kInFlight) {
      const auto q = queues_.find(s.queue);
      if (q == queues_.end() || q->second.fence->GetCompletedValue() < s.fence_value) continue;
      Process(i);
      s.state = SlotState::kFree;
    } else if (s.state == SlotState::kRecorded && frame_ - s.frame > 600) {
      lost.push_back(i);  // recorded but never submitted
    }
  }
  if (!lost.empty()) {
    stats_.dropped_slots += lost.size();
    ListWork work;
    work.records = lost;
    lock.unlock();
    AtReset(&work);
    lock.lock();
  }
  for (Allocator* a : {&copies_alloc_, &work_alloc_, &soup_alloc_, &blas_alloc_, &scratch_alloc_, &bulk_alloc_})
    a->Tick(frame_);
  for (auto it = groups_.begin(); it != groups_.end();) {
    Group& g = it->second;
    if (g.replaced_frame == 0 || frame_ - g.last_frame < kReplacedFrames || frame_ - g.replaced_frame < kReplacedFrames) {
      ++it;
      continue;
    }
    Drop(g);
    it = groups_.erase(it);
  }
  UpdateWants();
}

std::vector<std::string> Manager::Report() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> lines;
  uint32_t copied = 0, cut = 0, decoded = 0, ready = 0;
  uint64_t triangles = 0, blas_bytes = 0;
  for (auto& [fp, g] : groups_) {
    copied += g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
    cut += g.cut_done;
    decoded += g.decode_done;
    ready += g.blas_done;
    if (g.decode_done) triangles += g.decode.soup_triangles;
    for (const Range& r : g.blas) blas_bytes += r.bytes;
  }
  const Stats& n = stats_;
  const Stats& o = reported_;
  const auto d = [](uint64_t a, uint64_t b) { return static_cast<unsigned long long>(a - b); };
  char line[1200];
  snprintf(line, sizeof(line),
           "Capture: %zu groups (%llu new, %llu dropped), %u with all copies, %u cut, %u decoded, %u with BLASes; "
           "%.2f M triangles, BLASes %.0f MB; in use: copies %.1f of %u MB, work %.1f of %u MB, soup %.0f of %u MB, "
           "BLAS memory %.0f of %llu MB. This window: surveys culling %llu, LOD %llu, meshlet %llu, base %llu; "
           "copy requests %llu, done %llu (mips again %llu, sizes differ %llu, out of range %llu, no room %llu); "
           "cuts %llu of %llu recorded, sizes %llu, decodes %llu, BLAS builds %llu, checks %llu (skipped, depth "
           "touched: %llu); records read %llu (stale %llu, no free slot %llu, never submitted %llu).",
           groups_.size(), d(n.groups_new, o.groups_new), d(n.groups_dropped, o.groups_dropped), copied, cut,
           decoded, ready, triangles / 1e6, blas_bytes / 1048576.0,
           (copies_bytes_ - kStatusBytes - copies_alloc_.free_bytes()) / 1048576.0, copies_bytes_ >> 20,
           (work_bytes_ - kStatusBytes - work_alloc_.free_bytes()) / 1048576.0, work_bytes_ >> 20,
           (soup_triangles_ - soup_alloc_.free_bytes()) * 36.0 / 1048576.0, (soup_triangles_ * 36u) >> 20,
           (blas_bytes_ - blas_alloc_.free_bytes()) / 1048576.0, static_cast<unsigned long long>(blas_bytes_ >> 20),
           d(n.surveys[kC], o.surveys[kC]), d(n.surveys[kL], o.surveys[kL]), d(n.surveys[kM], o.surveys[kM]),
           d(n.surveys[kB], o.surveys[kB]), d(n.requests_sent, o.requests_sent), d(n.copies_done, o.copies_done),
           d(n.mips_recopies, o.mips_recopies), d(n.sizes_differ, o.sizes_differ), d(n.out_of_range, o.out_of_range),
           d(n.no_room, o.no_room), d(n.cuts_done, o.cuts_done), d(n.cuts_recorded, o.cuts_recorded),
           d(n.sizes_done, o.sizes_done), d(n.decodes_done, o.decodes_done), d(n.blas_built, o.blas_built),
           d(n.checks, o.checks), d(n.check_skipped_touched, o.check_skipped_touched), d(n.processed, o.processed),
           d(n.stale, o.stale), d(n.no_slot, o.no_slot), d(n.dropped_slots, o.dropped_slots));
  lines.push_back(line);
  for (auto& [fp, g] : groups_) {
    if (g.logged || !g.seen[kC] || !g.has_origin) continue;
    g.logged = true;
    snprintf(line, sizeof(line),
             "New group %s (global %u): %u control points, %u prefabs, %u meshes, %u meshlets (pool %u), %u "
             "vertices; origin %.0f %.0f %.0f.",
             Hex(fp).c_str(), g.global, g.counts[kC][0], g.counts[kC][1], g.counts[kC][2], g.counts[kM][1],
             g.counts[kB][1], g.counts[kB][4] / 3, g.origin[0], g.origin[1], g.origin[2]);
    lines.push_back(line);
  }
  for (std::string& note : notes_) lines.push_back(std::move(note));
  notes_.clear();
  reported_ = stats_;
  return lines;
}

std::vector<CheckResult> Manager::TakeChecks() {
  std::lock_guard lock(mutex_);
  std::vector<CheckResult> taken;
  taken.swap(checks_);
  return taken;
}

bool Manager::CutOf(uint64_t fingerprint, CutView* view) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || !it->second.cut_done) return false;
  const Group& g = it->second;
  view->mesh_count = g.counts[kC][2];
  view->runs = g.runs.offset;
  view->entries = g.entries.offset;
  view->capacity = g.entries.bytes / 8;
  memcpy(view->counters, g.cut_counters, sizeof(view->counters));
  return true;
}

bool Manager::CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  const int k = Index(kind);
  if (it == groups_.end() || !it->second.copy[k].done || array > 4) return false;
  *offset = it->second.copies[k][array].offset;
  *bytes = static_cast<uint32_t>(uint64_t{it->second.counts[k][array]} * survey::DwordsPerElement(kind, array) * 4);
  return true;
}

bool Manager::SoupOf(uint64_t fingerprint, uint32_t* first, std::vector<uint32_t>* mesh_triangles) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || !it->second.decode_done) return false;
  *first = it->second.soup.offset;
  *mesh_triangles = it->second.triangles;
  return true;
}

bool Manager::Ready(uint64_t fingerprint) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  return it != groups_.end() && it->second.blas_done;
}

size_t Manager::group_count() {
  std::lock_guard lock(mutex_);
  return groups_.size();
}

}  // namespace ff7rt::capture
