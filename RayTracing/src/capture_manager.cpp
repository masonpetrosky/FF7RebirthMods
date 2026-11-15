// SPDX-License-Identifier: MIT

#include "capture_manager.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "accel.hpp"
#include "capture.hpp"
#include "compute.hpp"
#include "kDepthCheck.h"
#include "kDepthCheckClear.h"
#include "kDepthCheckSample.h"
#include "kGroupInstances.h"
#include "kMeshRecords.h"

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
    case ListWork::State::kReadPixel:
      return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    case ListWork::State::kCopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case ListWork::State::kCopyDest: return D3D12_RESOURCE_STATE_COPY_DEST;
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

float Float(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

constexpr uint32_t kRequestRegion = survey::kMaxRequests * survey::kRequestBytes;
constexpr uint32_t kTableHalf = 1u << 20;  // BLAS address tables per check
constexpr uint32_t kHeapSlots = 64;

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Allocator and status words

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

// A range goes back whole: allocations are 256-byte multiples (a range read back keeps its exact size).
void Manager::Allocator::Insert(const Range& given) {
  const Range range{given.offset, (given.bytes + 255) & ~255u};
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

void Manager::Allocator::FreeNow(const Range& range) {
  if (range.bytes != 0) Insert(range);
}

void Manager::Allocator::Tick(uint64_t frame) {
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    if (frame - quarantine_[i].first < kQuarantineFrames)
      quarantine_[kept++] = quarantine_[i];
    else
      Insert(quarantine_[i].second);
  }
  quarantine_.resize(kept);
}

uint64_t Manager::Allocator::free_bytes() const {
  uint64_t n = 0;
  for (const Range& r : free_) n += r.bytes;
  return n;
}

bool Manager::StatusWords::Take(uint32_t* offset) {
  uint32_t word;
  if (!free_.empty()) {
    word = free_.back();
    free_.pop_back();
  } else if (next_ < capacity_) {
    word = next_++;
  } else {
    return false;
  }
  ++in_use_;
  *offset = word * 4;
  return true;
}

void Manager::StatusWords::Give(uint32_t offset, uint64_t frame) {
  if (offset == kNoWord) return;
  quarantine_.push_back({frame, offset / 4});
  --in_use_;
}

void Manager::StatusWords::Tick(uint64_t frame) {
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    if (frame - quarantine_[i].first < kQuarantineFrames)
      quarantine_[kept++] = quarantine_[i];
    else
      free_.push_back(quarantine_[i].second);
  }
  quarantine_.resize(kept);
}

// ---------------------------------------------------------------------------------------------------------------
// Setup

bool Manager::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  device_ = device;
  settings_ = settings;
  settings_.max_rebuilding = std::max<uint32_t>(settings_.max_rebuilding, 1);
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5_)))) {
    *error = "no ID3D12Device5 (ray tracing)";
    return false;
  }
  if (!survey::Initialize(device, error) || !capture::Initialize(device, error) || !draws::Initialize(device, error))
    return false;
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
  soup_uv_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{soup_triangles_} * 12, uav,
                        D3D12_RESOURCE_STATE_COMMON);
  masks_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{settings.mask_slots} * survey::kMaskSlotBytes, uav,
                      D3D12_RESOURCE_STATE_COMMON);
  records_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kRecords} * 8, uav, D3D12_RESOURCE_STATE_COMMON);
  records_alloc_.Reset(0, kRecords * 8);
  mask_alloc_.Reset(0, std::min<uint32_t>(settings.mask_slots, 4096) * 256);
  blas_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, blas_bytes_, uav,
                     D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  scratch_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scratch_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  survey_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSlots} * survey::kRecordStride, uav,
                       D3D12_RESOURCE_STATE_COMMON);
  readback_ = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSlots} * survey::kRecordStride,
                         D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  bulk_ = MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kBulkBytes, D3D12_RESOURCE_FLAG_NONE,
                     D3D12_RESOURCE_STATE_COPY_DEST);
  upload_ = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSlots} * kRequestRegion, D3D12_RESOURCE_FLAG_NONE,
                       D3D12_RESOURCE_STATE_GENERIC_READ);
  draw_instances_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kDrawRing} * 64, uav,
                               D3D12_RESOURCE_STATE_COMMON);
  if (copies_ == nullptr || work_ == nullptr || soup_ == nullptr || soup_uv_ == nullptr || masks_ == nullptr ||
      records_ == nullptr || blas_ == nullptr ||
      scratch_ == nullptr || survey_ == nullptr || readback_ == nullptr || bulk_ == nullptr || upload_ == nullptr ||
      draw_instances_ == nullptr) {
    *error = "the capture's buffers could not be created";
    return false;
  }
  if (FAILED(readback_->Map(0, nullptr, reinterpret_cast<void**>(&readback_bytes_))) ||
      FAILED(bulk_->Map(0, nullptr, reinterpret_cast<void**>(&bulk_bytes_))) ||
      FAILED(upload_->Map(0, nullptr, reinterpret_cast<void**>(&upload_bytes_)))) {
    *error = "the capture's readback or upload buffers could not be mapped";
    return false;
  }
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kHeapSlots,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap_)))) {
    *error = "the check's descriptor heap could not be created";
    return false;
  }
  heap_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  // The scenes (stage 2's at the sun's draw, and the check's: it traces one also when stage 2 is off): instance
  // regions, BLAS table regions, TLASes.
  scene_capacity_ = settings.max_instances + kMaxDrawInstances;
  scene_instances_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSceneRegions} * scene_capacity_ * 64, uav,
                                D3D12_RESOURCE_STATE_COMMON);
  scene_tables_ = MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSceneTableRegions} * kTableHalf,
                             D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO scene_info = {};
  if (scene_instances_ != nullptr) {
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS scene_inputs =
        accel::TlasInputs(scene_instances_->GetGPUVirtualAddress(), scene_capacity_);
    device5_->GetRaytracingAccelerationStructurePrebuildInfo(&scene_inputs, &scene_info);
  }
  for (ID3D12Resource*& t : scene_tlas_)
    t = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scene_info.ResultDataMaxSizeInBytes, uav,
                   D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  scene_tlas_scratch_ = MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scene_info.ScratchDataSizeInBytes, uav,
                                   D3D12_RESOURCE_STATE_COMMON);
  bool tlases = true;
  for (ID3D12Resource* t : scene_tlas_) tlases = tlases && t != nullptr;
  if (scene_instances_ == nullptr || scene_tables_ == nullptr || !tlases || scene_tlas_scratch_ == nullptr ||
      FAILED(scene_tables_->Map(0, nullptr, reinterpret_cast<void**>(&scene_tables_bytes_)))) {
    *error = "the scene's buffers could not be created";
    return false;
  }
  free_table_regions_.clear();
  for (uint32_t r = kSceneTableRegions; r-- > 0;) free_table_regions_.push_back(r);
  const D3D12_QUERY_HEAP_DESC query_desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kQueryPairs, 0};
  if (FAILED(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&timestamps_)))) timestamps_ = nullptr;  // no timing
  // The instance pass (group_instances.hlsl) and the check (depth_check.hlsl).
  const auto srv_static = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const auto volatile_data = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  instance_root_ = MakeRootSignature(device,
                                     {RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, srv_static),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data),
                                      RootConstants(2, 0, 8),
                                      RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, 0, volatile_data)},
                                     "instances", error);
  records_root_ = MakeRootSignature(device,
                                    {RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, volatile_data),
                                     RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                     RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
                                     RootConstants(0, 0, 8)},
                                    "records", error);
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
                                   RootConstants(0, 99, 8),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 3, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 4, 0, volatile_data),
                                   RootBuffer(D3D12_ROOT_PARAMETER_TYPE_SRV, 5, 0, volatile_data)},
                                  "check", error);
  instance_pso_ =
      compute::MakePipeline(device, instance_root_, kGroupInstances, sizeof(kGroupInstances), "instances", error);
  records_pso_ = records_root_ == nullptr ? nullptr
                                          : compute::MakePipeline(device, records_root_, kMeshRecords,
                                                                  sizeof(kMeshRecords), "records", error);
  check_clear_ =
      compute::MakePipeline(device, check_root_, kDepthCheckClear, sizeof(kDepthCheckClear), "check clear", error);
  check_pso_ = compute::MakePipeline(device, check_root_, kDepthCheck, sizeof(kDepthCheck), "check", error);
  check_sample_ =
      compute::MakePipeline(device, check_root_, kDepthCheckSample, sizeof(kDepthCheckSample), "check sample", error);
  if (instance_pso_ == nullptr || check_clear_ == nullptr || check_pso_ == nullptr || check_sample_ == nullptr)
    return false;
  // Our own command list for the check at the present, with a few allocators.
  for (ID3D12CommandAllocator*& allocator : check_allocators_)
    if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) {
      *error = "the check's command allocators could not be created";
      return false;
    }
  ID3D12GraphicsCommandList* check_list = nullptr;
  if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, check_allocators_[0], nullptr,
                                       IID_PPV_ARGS(&check_list))) ||
      FAILED(check_list->QueryInterface(IID_PPV_ARGS(&check_list_)))) {
    compute::Release(check_list);
    *error = "the check's command list could not be created";
    return false;
  }
  check_list->Release();
  check_list_->Close();
  copies_alloc_.Reset(kStatusBytes, copies_bytes_ - kStatusBytes);
  work_alloc_.Reset(kStatusBytes, work_bytes_ - kStatusBytes);
  soup_alloc_.Reset(0, soup_triangles_);
  blas_alloc_.Reset(0, static_cast<uint32_t>(blas_bytes_));
  scratch_alloc_.Reset(0, static_cast<uint32_t>(scratch_bytes_));
  bulk_alloc_.Reset(0, kBulkBytes);
  copy_words_.Reset(kStatusBytes / 4);
  work_words_.Reset(kStatusBytes / 4);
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
                      static_cast<IUnknown*>(soup_uv_), static_cast<IUnknown*>(masks_),
                      static_cast<IUnknown*>(records_), static_cast<IUnknown*>(records_pso_),
                      static_cast<IUnknown*>(records_root_),
                      static_cast<IUnknown*>(blas_), static_cast<IUnknown*>(scratch_),
                      static_cast<IUnknown*>(survey_), static_cast<IUnknown*>(readback_),
                      static_cast<IUnknown*>(bulk_), static_cast<IUnknown*>(upload_), static_cast<IUnknown*>(heap_),
                      static_cast<IUnknown*>(instance_pso_), static_cast<IUnknown*>(instance_root_),
                      static_cast<IUnknown*>(check_pso_), static_cast<IUnknown*>(check_clear_),
                      static_cast<IUnknown*>(check_root_), static_cast<IUnknown*>(timestamps_),
                      static_cast<IUnknown*>(check_sample_), static_cast<IUnknown*>(check_frame_),
                      static_cast<IUnknown*>(check_list_), static_cast<IUnknown*>(draw_instances_),
                      static_cast<IUnknown*>(scene_instances_), static_cast<IUnknown*>(scene_tables_),
                      static_cast<IUnknown*>(scene_tlas_scratch_), static_cast<IUnknown*>(device5_)})
    compute::Release(p);
  for (ID3D12Resource*& t : scene_tlas_) {
    compute::Release(t);
    t = nullptr;
  }
  scene_instances_ = scene_tables_ = scene_tlas_scratch_ = nullptr;
  scene_tables_bytes_ = nullptr;
  for (Scene& sc : scenes_) sc = Scene{};
  scene_next_ = 0;
  free_table_regions_.clear();
  check_region_ = kNoWord;
  pending_check_ = PendingCheck{};
  env_globals_ = 0;
  draw_blocks_.clear();
  newest_view_frame_ = 0;
  view_frame_known_ = false;
  draw_ring_next_ = 0;
  sections_.clear();
  draw_frames_ = 0;
  occurrence_views_.clear();
  draw_masks_.clear();
  copies_ = work_ = soup_ = soup_uv_ = masks_ = records_ = blas_ = scratch_ = survey_ = readback_ = bulk_ = upload_ =
      nullptr;
  records_pso_ = nullptr;
  records_root_ = nullptr;
  heap_ = nullptr;
  instance_pso_ = check_pso_ = check_clear_ = nullptr;
  instance_root_ = check_root_ = nullptr;
  timestamps_ = nullptr;
  check_sample_ = nullptr;
  check_frame_ = nullptr;
  check_list_ = nullptr;
  draw_instances_ = nullptr;
  draws::Shutdown();
  for (ID3D12CommandAllocator*& allocator : check_allocators_) {
    compute::Release(allocator);
    allocator = nullptr;
  }
  device5_ = nullptr;
  readback_bytes_ = bulk_bytes_ = upload_bytes_ = nullptr;
  groups_.clear();
  globals_.clear();
}

namespace {
// Adds the time from its making to its end to a total, in nanoseconds.
struct CpuTimer {
  explicit CpuTimer(uint64_t* total) : total(total) {}
  ~CpuTimer() {
    *total += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
  }
  uint64_t* total;
  std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};
}  // namespace

uint32_t Manager::AllocateSlot(Purpose purpose) {
  for (uint32_t i = 0; i < kSlots; ++i) {
    const uint32_t slot = (next_slot_ + i) % kSlots;
    if (slots_[slot].state != SlotState::kFree) continue;
    next_slot_ = (slot + 1) % kSlots;
    slots_[slot] = Slot{};
    slots_[slot].use = ++slot_uses_;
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

uint32_t Manager::Ticket() {
  const uint32_t ticket = next_ticket_++;
  if (next_ticket_ == 0) next_ticket_ = 1;  // a status word that was never used holds 0
  return ticket;
}

uint32_t Manager::BeginTiming(ID3D12GraphicsCommandList* list) {
  if (timestamps_ == nullptr) return kNoWord;
  const uint32_t query = 2 * next_query_;
  next_query_ = (next_query_ + 1) % kQueryPairs;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query);
  return query;
}

void Manager::EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind) {
  if (query == kNoWord) return;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
  work->timings.push_back({query, kind});
}

void Manager::Note(const std::string& line) {
  if (notes_.size() < kNotesPerWindow)
    notes_.push_back(line);
  else
    ++notes_dropped_;
}

bool Manager::AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, uint32_t serial, const Range& source) {
  Range readback;
  if (source.bytes == 0 || !bulk_alloc_.Allocate(source.bytes, &readback)) return false;
  Bulk b;
  b.what = what;
  b.fingerprint = fingerprint;
  b.serial = serial;
  b.source_offset = source.offset;
  b.readback = {readback.offset, source.bytes};
  slots_[slot].bulk.push_back(b);
  return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The group pipeline

bool Manager::PlanCopy(Group& g, PassKind kind, uint32_t mask) {
  const int k = Index(kind);
  CopyRequest r;
  Range ranges[5] = {};
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    const uint64_t bytes = uint64_t{g.counts[k][a]} * survey::DwordsPerElement(kind, a) * 4;
    if (bytes > copies_bytes_ || !copies_alloc_.Allocate(static_cast<uint32_t>(bytes), &ranges[a])) {
      for (uint32_t b = 0; b < a; ++b) copies_alloc_.FreeNow(ranges[b]);
      ++stats_.no_room;
      return false;
    }
    r.destinations[a] = ranges[a].offset;
    r.counts[a] = g.counts[k][a];
  }
  if (!copy_words_.Take(&r.status_word)) {
    for (const Range& range : ranges) copies_alloc_.FreeNow(range);
    ++stats_.no_status;
    return false;
  }
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    copies_alloc_.Free(g.copies[k][a], frame_);  // a copy this one replaces
    g.copies[k][a] = ranges[a];
  }
  CancelCopy(g.copy[k]);
  r.mask = mask;
  r.ticket = Ticket();
  r.active = true;
  r.planned = frame_;
  g.copy[k] = r;
  return true;
}

void Manager::CancelCopy(CopyRequest& r) {
  copy_words_.Give(r.status_word, frame_);
  r = CopyRequest{};
}

void Manager::StartGeneration(Group& g) {
  g.next = Generation{};
  Enter(g.next, Stage::kCopying);
  g.next.serial = next_serial_++;
  g.next.started = frame_;
  g.rebuild_frame = frame_;
}

void Manager::FreeGeneration(Generation& n) {
  for (Range* r : {&n.runs, &n.entries, &n.mesh_triangles, &n.entry_offsets, &n.mesh_base}) work_alloc_.Free(*r, frame_);
  records_alloc_.Free(n.records, frame_);
  soup_alloc_.Free(n.soup, frame_);
  for (const Range& r : n.blas) blas_alloc_.Free(r, frame_);
  work_words_.Give(n.size.status_word, frame_);
  work_words_.Give(n.decode.status_word, frame_);
  n = Generation{};
}

void Manager::Swap(Group& g) {
  Generation& a = g.active;
  Generation& n = g.next;
  const bool rebuild = a.stage == Stage::kComplete;
  uint32_t built = 0, reused = 0;
  uint64_t bytes = 0;
  for (size_t p = 0; p < n.prefabs.size(); ++p) {
    if (n.prefabs[p] == PrefabState::kReuse && p < a.blas.size()) {
      n.blas[p] = a.blas[p];  // it now belongs to this generation
      a.blas[p] = Range{};
      ++reused;
    } else if (n.prefabs[p] == PrefabState::kBuilt) {
      ++built;
    }
    bytes += n.blas[p].bytes;
  }
  if (rebuild) {
    ++stats_.rebuilds_done;
    stats_.prefabs_rebuilt += built;
    stats_.prefabs_reused += reused;
  } else {
    ++stats_.first_builds;
    char line[256];
    snprintf(line, sizeof(line), "Group %s: %u of %zu prefabs have a BLAS (%.1f MB).", Hex(g.fingerprint).c_str(),
             built, n.prefabs.size(), bytes / 1048576.0);
    Note(line);
  }
  FreeGeneration(a);  // the BLASes kept moved above
  a = std::move(n);
  Enter(a, Stage::kComplete);
  n = Generation{};
}

void Manager::FreeMasks(Group& g) {
  work_alloc_.Free(g.mask_table, frame_);
  g.mask_table = Range{};
  for (const uint32_t slot : g.mask_slots) mask_alloc_.Free({slot * 256, 256}, frame_);
  g.mask_slots.clear();
  Group::MaskRound& r = g.mask_round;
  if (r.active) {  // its readback will find no group: everything goes back now, after the quarantine
    mask_alloc_.Free({r.first_slot * 256, survey::kMaskClaims * 256}, frame_);
    work_alloc_.Free(r.list, frame_);
    work_words_.Give(r.status_word, frame_);
  }
  r = Group::MaskRound{};
}

void Manager::Drop(Group& g) {
  FreeMasks(g);
  FreeGeneration(g.next);
  FreeGeneration(g.active);
  for (int k = 0; k < kPassKinds; ++k) {
    for (Range& r : g.copies[k]) {
      copies_alloc_.Free(r, frame_);
      r = Range{};
    }
    CancelCopy(g.copy[k]);
  }
  if (g.global != 0xFFFFFFFFu) {
    const auto it = globals_.find(g.global);
    if (it != globals_.end() && it->second == g.fingerprint) globals_.erase(it);
  }
  ++stats_.groups_dropped;
}

void Manager::Advance(Group& g) {
  Generation& n = g.next;
  if (n.stage == Stage::kSize && n.size.mode == 0) {
    const uint32_t meshes = g.counts[kC][2], entries = std::max<uint32_t>(n.cut_counters[0], 1);
    if (meshes == 0) {
      n.triangles.clear();
      Enter(n, Stage::kDecode);
    } else {
      Range triangles, offsets;
      uint32_t word = kNoWord;
      if (uint64_t{4} * meshes > work_bytes_ || uint64_t{4} * entries > work_bytes_ ||
          !work_alloc_.Allocate(4 * meshes, &triangles)) {
        ++stats_.no_room;
        return;
      }
      if (!work_alloc_.Allocate(4 * entries, &offsets)) {
        work_alloc_.FreeNow(triangles);
        ++stats_.no_room;
        return;
      }
      if (!work_words_.Take(&word)) {
        work_alloc_.FreeNow(triangles);
        work_alloc_.FreeNow(offsets);
        ++stats_.no_status;
        return;
      }
      n.mesh_triangles = triangles;
      n.entry_offsets = offsets;
      survey::DecodeRequest& r = n.size;
      r.fingerprint = g.fingerprint;
      r.mode = 1;
      r.status_word = word;
      r.ticket = Ticket();
      r.runs = n.runs.offset;
      r.entries = n.entries.offset;
      r.mesh_triangles = triangles.offset;
      r.entry_offsets = offsets.offset;
      r.mesh_count = meshes;
      r.entry_count = n.cut_counters[0];
    }
  }
  if (n.stage == Stage::kDecode && n.decode.mode == 0) {
    uint64_t total = 0;
    for (const uint32_t t : n.triangles) total += t;
    if (total == 0) {
      Enter(n, Stage::kBuild);  // nothing to decode or build
    } else {
      const uint32_t meshes = static_cast<uint32_t>(n.triangles.size());
      Range soup, base;
      uint32_t word = kNoWord;
      if (total > soup_triangles_ || !soup_alloc_.Allocate(static_cast<uint32_t>(total), &soup)) {
        ++stats_.no_room;
        return;
      }
      if (!work_alloc_.Allocate(4 * meshes, &base)) {
        soup_alloc_.FreeNow(soup);
        ++stats_.no_room;
        return;
      }
      if (!work_words_.Take(&word)) {
        soup_alloc_.FreeNow(soup);
        work_alloc_.FreeNow(base);
        ++stats_.no_status;
        return;
      }
      n.soup = soup;
      n.mesh_base = base;
      n.decode = n.size;
      n.decode.mode = 2;
      n.decode.status_word = word;
      n.decode.ticket = Ticket();
      n.decode.mesh_base = base.offset;
      n.decode.soup_first = soup.offset;
      n.decode.soup_triangles = static_cast<uint32_t>(total);
    }
  }
  if (n.stage == Stage::kBuild && !n.planned && g.prefabs_known) PlanPrefabs(g);
}

// Per prefab: no triangles (no BLAS), the generation in use's BLAS (a rebuild where none of its meshes changed), or a
// build.
void Manager::PlanPrefabs(Group& g) {
  Generation& n = g.next;
  const Generation& a = g.active;
  const bool rebuild = a.stage == Stage::kComplete;
  const size_t meshes = n.triangles.size();
  n.bases.assign(meshes, 0);
  uint32_t total = 0;
  for (size_t m = 0; m < meshes; ++m) {
    n.bases[m] = total;
    total += n.triangles[m];
  }
  const size_t count = g.prefabs.size();
  n.prefabs.assign(count, PrefabState::kEmpty);
  n.blas.assign(count, Range{});
  n.blas_addresses.assign(count, 0);
  n.unbuilt = n.unrecorded = n.cursor = 0;
  for (size_t p = 0; p < count; ++p) {
    const auto [first, last] = g.prefabs[p];
    uint64_t triangles = 0;
    bool changed = !rebuild;
    for (uint64_t m = first; m <= last && m < meshes; ++m) {
      triangles += n.triangles[m];
      changed = changed || (m < n.changed.size() && n.changed[m] != 0);
    }
    if (triangles == 0) continue;
    if (!changed && p < a.blas_addresses.size() && a.blas_addresses[p] != 0) {
      n.prefabs[p] = PrefabState::kReuse;
      n.blas_addresses[p] = a.blas_addresses[p];
      continue;
    }
    n.prefabs[p] = PrefabState::kWanted;
    ++n.unbuilt;
    ++n.unrecorded;
  }
  n.planned = true;
  if (n.unbuilt == 0) Swap(g);
}

// First generations start at once; a rebuild starts when the resident mips differ from the copy's, at most every
// rebuild_frames per group and max_rebuilding at a time (the longest waiting first).
void Manager::PlanRebuilds() {
  uint32_t rebuilding = 0;
  std::vector<Group*> waiting;
  for (auto& [fp, g] : groups_) {
    if (g.active.stage == Stage::kNone && g.next.stage == Stage::kNone) {
      StartGeneration(g);
      continue;
    }
    if (g.active.stage != Stage::kComplete) continue;
    if (g.next.stage != Stage::kNone) {
      // One waiting for a pass that does not come (its group out of view) does not hold the others up.
      if (g.next.stage == Stage::kBuild || frame_ - g.next.since < settings_.stuck_frames) ++rebuilding;
      continue;
    }
    if (g.copy[kC].done && g.mips_hash != g.copied_mips_hash && frame_ - g.rebuild_frame >= settings_.rebuild_frames)
      waiting.push_back(&g);
  }
  std::sort(waiting.begin(), waiting.end(),
            [](const Group* x, const Group* y) { return x->mips_changed_frame < y->mips_changed_frame; });
  for (Group* g : waiting) {
    if (rebuilding >= settings_.max_rebuilding) break;
    if (!PlanCopy(*g, PassKind::kCulling, kMipsMask)) break;  // no room: later
    g->copied_mips_hash = g->mips_hash;
    g->mips_changed_frame = 0;
    StartGeneration(*g);
    ++rebuilding;
    ++stats_.rebuilds;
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
    survey::WriteRequest(requests + s.requests.size() * survey::kRequestBytes, fp, r.mask, r.status_word, r.ticket,
                         r.destinations, r.counts);
    s.requests.push_back({fp, r.ticket});
  }
  const uint32_t timing = BeginTiming(list);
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
  EndTiming(list, work, timing, kChainSurveys);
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

void Manager::AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  std::lock_guard lock(mutex_);
  if (work->masked.size() < 8) work->masked.push_back({game, heap});
}

// The masked prepass dispatches of this list (docs/plan.md, stage 0 design 2): rounds for the groups a masked prepass
// found lately, a survey per dispatch with every round's request (a round runs in the first dispatch that references
// its group, game_survey.hlsl "Masks"), the rounds' lists read back with the last.
void Manager::RecordMasks(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (work->masked.empty() || masks_ == nullptr) return;
  std::vector<uint64_t> rounds;
  bool cleared = false;
  const D3D12_GPU_VIRTUAL_ADDRESS work_va = work_->GetGPUVirtualAddress();
  for (auto& [fp, g] : groups_) {
    if (rounds.size() == kMaskRoundsPerClose) break;
    Group::MaskRound& r = g.mask_round;
    if (r.active || g.masked_frame == 0 || frame_ - g.masked_frame > kMaskSeenFrames) continue;
    const uint64_t wait = g.mask_round_claims != 0 ? kMaskRoundFrames : kMaskIdleFrames;
    if (g.mask_round_frame != 0 && frame_ - g.mask_round_frame < wait) continue;
    if (g.mask_table.bytes == 0) {  // the group's table: zeroed in this list, before its first round
      if (!work_alloc_.Allocate(4 * survey::kMaskMaterials, &g.mask_table)) {
        ++stats_.masks_no_room;
        break;
      }
      Use(list, work_, &work->work, ListWork::State::kUav);
      draws::RecordClearCounters(list, work_va, g.mask_table.offset, survey::kMaskMaterials);
      cleared = true;
    }
    Range slots;
    if (!mask_alloc_.Allocate(survey::kMaskClaims * 256, &slots)) {
      ++stats_.masks_no_room;
      break;
    }
    if (!work_alloc_.Allocate(survey::kMaskListBytes, &r.list)) {
      mask_alloc_.FreeNow(slots);
      ++stats_.masks_no_room;
      break;
    }
    if (!work_words_.Take(&r.status_word)) {
      mask_alloc_.FreeNow(slots);
      work_alloc_.FreeNow(r.list);
      r = Group::MaskRound{};
      ++stats_.no_status;
      break;
    }
    Use(list, work_, &work->work, ListWork::State::kUav);
    draws::RecordClearCounters(list, work_va, r.list.offset, 4);  // the claim count
    cleared = true;
    r.first_slot = slots.offset / 256;
    r.ticket = Ticket();
    r.active = true;
    rounds.push_back(fp);
  }
  if (cleared) compute::UavBarrier(list);
  if (rounds.empty() && !masked_surveys_) return;
  ID3D12DescriptorHeap* bound = nullptr;
  const uint32_t timing = BeginTiming(list);
  uint32_t last = kSlots;
  for (const ListWork::Base& m : work->masked) {
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) break;
    Slot& s = slots_[slot];
    s.kind = PassKind::kMasked;
    uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
    for (const uint64_t fp : rounds) {
      const Group& g = groups_[fp];
      survey::MaskRequest q;
      q.fingerprint = fp;
      q.status_word = g.mask_round.status_word;
      q.ticket = g.mask_round.ticket;
      q.table = g.mask_table.offset;
      q.list = g.mask_round.list.offset;
      q.first_slot = g.mask_round.first_slot;
      q.slots = std::min<uint32_t>(settings_.mask_slots, 4096);
      survey::WriteMaskRequest(requests + s.requests.size() * survey::kRequestBytes, q);
      s.requests.push_back({fp, q.ticket});
    }
    if (m.heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {m.heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = m.heap;
    }
    Use(list, survey_, &work->survey, ListWork::State::kUav);
    Use(list, work_, &work->work, ListWork::State::kUav);
    if (!rounds.empty()) Use(list, masks_, &work->masks, ListWork::State::kUav);
    survey::Outputs out;
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = work_va;
    out.arena_bytes = work_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
    out.request_count = static_cast<uint32_t>(s.requests.size());
    if (!rounds.empty()) out.masks = masks_->GetGPUVirtualAddress();
    survey::Record(list, m.game, out);
    work->records.push_back(slot);
    ++stats_.surveys[Index(PassKind::kMasked)];
    last = slot;
  }
  EndTiming(list, work, timing, kBaseSurveys);
  // The rounds' lists, read after every dispatch's claims and copies; without a survey slot the rounds are undone.
  for (const uint64_t fp : rounds) {
    Group& g = groups_[fp];
    if (last == kSlots || !AddBulk(last, Bulk::What::kMaskList, fp, g.mask_round.ticket, g.mask_round.list))
      EndMaskRound(g, nullptr);
  }
}

// Per generation in use its mesh records (mesh_records.hlsl), when it is new or its group's masks changed.
void Manager::RecordRecords(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (records_pso_ == nullptr) return;
  bool bound = false;
  uint32_t timing = kNoWord;
  for (auto& [fp, g] : groups_) {
    Generation& a = g.active;
    if (a.stage != Stage::kComplete || a.records_masks == g.masks_version || g.copies[kC][2].bytes == 0 ||
        a.mesh_base.bytes == 0)
      continue;
    const uint32_t meshes = static_cast<uint32_t>(a.triangles.size());
    if (a.records.bytes == 0 && (meshes == 0 || !records_alloc_.Allocate(meshes * 8, &a.records))) continue;
    if (!bound) {
      timing = BeginTiming(list);
      Use(list, copies_, &work->copies, ListWork::State::kRead);
      Use(list, records_, &work->mesh_records, ListWork::State::kUav);
      Use(list, work_, &work->work, ListWork::State::kUav);
      list->SetComputeRootSignature(records_root_);
      list->SetPipelineState(records_pso_);
      list->SetComputeRootUnorderedAccessView(1, records_->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, work_->GetGPUVirtualAddress());
      bound = true;
    }
    list->SetComputeRootShaderResourceView(0, copies_->GetGPUVirtualAddress() + g.copies[kC][2].offset);
    const uint32_t constants[8] = {meshes,
                                   a.soup.offset,
                                   a.mesh_base.offset,
                                   g.mask_table.bytes != 0 ? g.mask_table.offset : kNoWord,
                                   a.records.offset / 8,
                                   kRecords,
                                   work_bytes_,
                                   g.counts[kC][2]};
    list->SetComputeRoot32BitConstants(3, 8, constants, 0);
    list->Dispatch((meshes + 63) / 64, 1, 1);
    a.records_masks = g.masks_version;
  }
  if (bound) {
    compute::UavBarrier(list);
    EndTiming(list, work, timing, kCuts);
  }
}

uint32_t Manager::RecordsOf(uint64_t fingerprint) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.active.records_masks == kNoWord) return kNoWord;
  return it->second.active.records.offset / 8;
}

void Manager::EndMaskRound(Group& g, const uint8_t* list) {
  Group::MaskRound& r = g.mask_round;
  if (!r.active) return;
  uint32_t count = 0;
  if (list != nullptr) memcpy(&count, list, 4);
  count = std::min(count, survey::kMaskClaims);
  for (uint32_t i = 0; i < survey::kMaskClaims; ++i) {
    uint32_t record = 0;
    if (i < count) memcpy(&record, list + 16 + survey::kMaskClaims * 8 + 4 * i, 4);
    if ((record & 0xC0000000u) == survey::kMaskMasked) {
      g.mask_slots.push_back(r.first_slot + i);
      ++stats_.masks_masked;
      continue;
    }
    if (record == survey::kMaskOpaque) ++stats_.masks_opaque;
    if (record == survey::kMaskTransparent) ++stats_.masks_transparent;
    mask_alloc_.Free({(r.first_slot + i) * 256, 256}, frame_);  // unused (the GPU may still be reading the list)
  }
  if (list != nullptr) {
    ++stats_.mask_rounds;
    if (count != 0) {
      ++stats_.mask_rounds_claimed;
      ++g.masks_version;
    }
  }
  g.mask_round_claims = count;
  g.mask_round_frame = frame_;
  work_alloc_.Free(r.list, frame_);
  work_words_.Give(r.status_word, frame_);
  r = Group::MaskRound{};
}

void Manager::RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work) {
  Generation& n = g.next;
  CutInputs in;
  in.mesh_count = g.counts[kC][2];
  in.mip_count = g.counts[kC][3];
  in.node_count = g.counts[kL][2];
  in.lod_group_count = g.counts[kL][1];
  in.index_count = g.counts[kM][2];
  in.meshlet_count = g.counts[kM][1];
  if (in.mesh_count == 0) {  // nothing to cut, size, decode or build
    if (g.active.stage == Stage::kComplete) {
      ++stats_.rebuilds_unchanged;
      FreeGeneration(n);
    } else {
      n.cut.clear();
      Enter(n, Stage::kSize);
    }
    return;
  }
  const uint32_t capacity = std::max<uint32_t>(in.meshlet_count, 1);
  if (n.runs.bytes == 0) {
    Range runs, entries;
    if (uint64_t{16} * in.mesh_count > work_bytes_ || uint64_t{8} * capacity > work_bytes_ ||
        !work_alloc_.Allocate(16 * in.mesh_count, &runs)) {
      ++stats_.no_room;
      return;
    }
    if (!work_alloc_.Allocate(8 * capacity, &entries)) {
      work_alloc_.FreeNow(runs);
      ++stats_.no_room;
      return;
    }
    n.runs = runs;
    n.entries = entries;
  }
  const uint32_t slot = AllocateSlot(Purpose::kCut);
  if (slot == kSlots) return;
  // The runs come back with the counters: a rebuild compares them with the generation in use.
  if (!AddBulk(slot, Bulk::What::kRuns, g.fingerprint, n.serial, {n.runs.offset, 16 * in.mesh_count})) {
    slots_[slot].state = SlotState::kFree;
    return;
  }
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
  out.meshes = w + n.runs.offset;
  out.meshlets = w + n.entries.offset;
  out.counters = survey_->GetGPUVirtualAddress() + uint64_t{slot} * survey::kRecordStride + 64;
  out.capacity = capacity;
  out.marker = 0xC0700000u | slot;
  capture::RecordCut(list, in, out);
  slots_[slot].fingerprint = g.fingerprint;
  slots_[slot].serial = n.serial;
  work->records.push_back(slot);
  Enter(n, Stage::kCut);
  ++stats_.cuts_recorded;
}

// The wanted prefabs' BLASes, first generations before rebuilds (each the longest waiting first), within the frame's
// budget. Each build has its own scratch range, given back once the slot is read.
void Manager::RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work) {
  const auto over_budget = [&](uint64_t triangles) {
    return builds_this_frame_ != 0 && (builds_this_frame_ >= settings_.blas_builds_per_frame ||
                                       triangles_this_frame_ + triangles > settings_.blas_triangles_per_frame);
  };
  if (over_budget(0)) return;
  std::vector<Group*> due;
  for (auto& [fp, g] : groups_)
    if (g.next.stage == Stage::kBuild && g.next.planned && g.next.unrecorded != 0) due.push_back(&g);
  if (due.empty()) return;
  std::sort(due.begin(), due.end(), [](const Group* x, const Group* y) {
    const bool x_rebuild = x->active.stage == Stage::kComplete, y_rebuild = y->active.stage == Stage::kComplete;
    return x_rebuild != y_rebuild ? !x_rebuild : x->next.started < y->next.started;
  });
  const D3D12_GPU_VIRTUAL_ADDRESS soup = soup_->GetGPUVirtualAddress(), blas_va = blas_->GetGPUVirtualAddress(),
                                  scratch_va = scratch_->GetGPUVirtualAddress();
  uint32_t slot = kSlots, timing = kNoWord;
  ID3D12GraphicsCommandList4* list4 = nullptr;
  std::vector<accel::SoupGeometry> geometries;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
  uint32_t recorded = 0;
  bool stop = false;
  for (Group* gp : due) {
    Group& g = *gp;
    Generation& n = g.next;
    uint32_t p = n.cursor;
    for (; p < n.prefabs.size(); ++p) {
      if (n.prefabs[p] != PrefabState::kWanted) continue;
      // Per prefab its meshes [first, last] (inclusive, as the culling pass walks them) with triangles.
      const auto [first, last] = g.prefabs[p];
      geometries.clear();
      uint64_t triangles = 0;
      for (uint64_t m = first; m <= last && m < n.triangles.size(); ++m) {
        if (n.triangles[m] == 0) continue;
        geometries.push_back({soup + (uint64_t{n.soup.offset} + n.bases[m]) * 36, n.triangles[m]});
        triangles += n.triangles[m];
      }
      if (over_budget(triangles)) {
        stop = true;
        break;
      }
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
      desc.Inputs = accel::BlasInputs(geometries, &descs,
                                      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
                                      D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
      device5_->GetRaytracingAccelerationStructurePrebuildInfo(&desc.Inputs, &info);
      Range blas, scratch;
      if (info.ResultDataMaxSizeInBytes > blas_bytes_ ||
          !blas_alloc_.Allocate(static_cast<uint32_t>(info.ResultDataMaxSizeInBytes), &blas)) {
        ++stats_.no_room;
        stop = true;
        break;
      }
      if (info.ScratchDataSizeInBytes > scratch_bytes_ ||
          !scratch_alloc_.Allocate(static_cast<uint32_t>(info.ScratchDataSizeInBytes), &scratch)) {
        blas_alloc_.FreeNow(blas);
        ++stats_.no_room;
        stop = true;
        break;
      }
      if (slot == kSlots) {
        slot = AllocateSlot(Purpose::kBlas);
        if (slot != kSlots && FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) {
          slots_[slot].state = SlotState::kFree;
          slot = kSlots;
        }
        if (slot == kSlots) {
          blas_alloc_.FreeNow(blas);
          scratch_alloc_.FreeNow(scratch);
          stop = true;
          break;
        }
        Use(list, soup_, &work->soup, ListWork::State::kRead);
        timing = BeginTiming(list);
      }
      desc.DestAccelerationStructureData = blas_va + blas.offset;
      desc.ScratchAccelerationStructureData = scratch_va + scratch.offset;
      list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
      n.blas[p] = blas;
      n.blas_addresses[p] = blas_va + blas.offset;
      n.prefabs[p] = PrefabState::kRecorded;
      --n.unrecorded;
      slots_[slot].builds.push_back({g.fingerprint, n.serial, p});
      slots_[slot].scratch.push_back(scratch);
      ++builds_this_frame_;
      triangles_this_frame_ += triangles;
      stats_.blas_triangles += triangles;
      ++recorded;
    }
    n.cursor = p;  // every prefab before p is recorded or not wanted
    if (stop) break;
  }
  if (slot == kSlots) return;
  list4->Release();
  compute::UavBarrier(list);  // the BLASes, before anything in this list reads them
  EndTiming(list, work, timing, kBlasBuilds);
  work->records.push_back(slot);
  stats_.blas_built += recorded;
}

// At a base pass close with the scene depth: our copy of its samples, the View rows and the origin, for the check
// recorded at a present (depth_check.hlsl, Sample), traced against the scene of this dispatch's view.
void Manager::RecordSample(ID3D12GraphicsCommandList* list, ListWork* work) {
  bool any = false;
  for (auto& [fp, g] : groups_) any = any || (g.active.stage == Stage::kComplete && g.has_origin);
  if (!any) return;
  const D3D12_RESOURCE_DESC depth_desc = work->depth.depth->GetDesc();
  const uint32_t step = std::max<uint32_t>(settings_.check_step, 1);
  const uint32_t samples_x = static_cast<uint32_t>((depth_desc.Width + step - 1) / step);
  const uint32_t samples_y = (depth_desc.Height + step - 1) / step;
  const uint64_t bytes = kFrameViewBytes + uint64_t{samples_x} * samples_y * 4;
  if (bytes > check_frame_bytes_) {  // no check is in flight here (check_recorded_), so the old one is free
    compute::Release(check_frame_);
    check_frame_bytes_ = static_cast<uint32_t>((bytes + (1u << 20) - 1) & ~uint64_t{(1u << 20) - 1});
    check_frame_ = MakeBuffer(device_, D3D12_HEAP_TYPE_DEFAULT, check_frame_bytes_,
                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (check_frame_ == nullptr) {
      check_frame_bytes_ = 0;
      return;
    }
  }
  const uint32_t timing = BeginTiming(list);
  // The depth's SRV in our heap (a new slot each time: an earlier sample may still be reading the last one).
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
  list->SetComputeRootSignature(check_root_);
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootConstantBufferView(4, work->depth.view);
  list->SetComputeRootUnorderedAccessView(7, check_frame_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(8, work->depth.globals);
  const uint32_t constants[8] = {0, 0xFFFFFFFFu, step, samples_x, samples_y, 0, kFrameViewBytes, 0};
  list->SetComputeRoot32BitConstants(5, 8, constants, 0);
  list->SetPipelineState(check_sample_);
  list->Dispatch((samples_x + 7) / 8, (samples_y + 7) / 8, 1);
  EndTiming(list, work, timing, kCheck);
  pending_check_ = {.sampled = true,
                    .view_key = work->depth.view_key,
                    .sampled_frame = frame_,
                    .view_frame = work->depth.view_frame,
                    .samples_x = samples_x,
                    .samples_y = samples_y,
                    .step = step};
  work->check_sampled = true;
  check_recorded_ = true;
  check_wanted_ = false;
}

// At a present, in a command list of ours on the queue the check's sample was submitted to: the rays through the
// sampled depths (depth_check.hlsl, Check) against the scene of the sample's view, then the record's readback. That
// scene is `region` when a sun's draw built it (its list submitted to the same queue, so it is built before ours runs:
// the check measures the very TLAS the sun's pass traces); kSceneRegions when none came (the scene is off, or there was
// no sun's draw for that view), and it is then built first in this list (RecordScene, with the sample's own copy of
// the View rows and the origin).
void Manager::RecordCheckList(ID3D12CommandQueue* queue, uint32_t region) {
  const PendingCheck pc = pending_check_;
  pending_check_ = PendingCheck{};
  check_recorded_ = false;  // unless recorded below
  if (check_list_ == nullptr || check_frame_ == nullptr || queue == nullptr) return;
  // Our allocator, once the GPU is done with its last list.
  const uint32_t a = check_allocator_next_;
  if (check_allocator_queues_[a] != nullptr) {
    const auto q = queues_.find(check_allocator_queues_[a]);
    if (q != queues_.end() && q->second.fence->GetCompletedValue() < check_allocator_values_[a]) return;
  }
  Queue& q = queues_[queue];
  if (q.frequency == 0 && FAILED(queue->GetTimestampFrequency(&q.frequency))) q.frequency = 0;
  if (q.fence == nullptr && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence)))) return;
  Range image;
  if (settings_.check_image && !work_alloc_.Allocate(pc.samples_x * pc.samples_y * 8, &image)) image = Range{};
  const uint32_t slot = AllocateSlot(Purpose::kCheck);
  if (slot == kSlots) {
    work_alloc_.FreeNow(image);
    return;
  }
  if (FAILED(check_allocators_[a]->Reset()) || FAILED(check_list_->Reset(check_allocators_[a], nullptr))) {
    work_alloc_.FreeNow(image);
    slots_[slot].state = SlotState::kFree;
    return;
  }
  check_allocator_next_ = (a + 1) % kCheckAllocators;
  ID3D12GraphicsCommandList* list = check_list_;
  ListWork work;
  work.records.push_back(slot);  // first: the list's timings go into its record
  const D3D12_GPU_VIRTUAL_ADDRESS frame = check_frame_->GetGPUVirtualAddress();
  const bool own = region >= kSceneRegions;
  if (own) {
    std::string why;
    region = RecordScene(list, &work, frame, frame + 4096, pc.view_key, kTlas, &why);
  }
  if (region >= kSceneRegions) {  // no scene to trace
    list->Close();
    work_alloc_.FreeNow(image);
    ResetLocked(&work);
    ++stats_.checks_no_scene;
    return;
  }
  const Scene& scene = scenes_[region];
  const uint32_t rays = BeginTiming(list);
  Use(list, survey_, &work.survey, ListWork::State::kUav);
  Use(list, work_, &work.work, ListWork::State::kUav);
  Use(list, records_, &work.mesh_records, ListWork::State::kRead);
  Use(list, soup_uv_, &work.soup_uv, ListWork::State::kRead);
  Use(list, masks_, &work.masks, ListWork::State::kRead);
  list->SetComputeRootSignature(check_root_);
  list->SetComputeRootShaderResourceView(1, scene_tlas_[region]->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(9, records_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(10, soup_uv_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(11, masks_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(2, survey_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(3, work_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(4, frame);
  list->SetComputeRootShaderResourceView(6, frame);
  const uint32_t constants[8] = {slot * survey::kRecordStride + 64,
                                 image.bytes != 0 ? image.offset : 0xFFFFFFFFu,
                                 pc.step,
                                 pc.samples_x,
                                 pc.samples_y,
                                 0xC4EC0000u | slot,
                                 kFrameViewBytes,
                                 0};
  list->SetComputeRoot32BitConstants(5, 8, constants, 0);
  list->SetPipelineState(check_clear_);
  list->Dispatch(2, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(check_pso_);
  list->Dispatch((pc.samples_x + 7) / 8, (pc.samples_y + 7) / 8, 1);
  compute::UavBarrier(list);
  EndTiming(list, &work, rays, kCheck);
  Slot& s = slots_[slot];
  s.check_groups = scene.groups;
  s.check_instances = scene.environment;
  s.check_draw_instances = scene.draws;
  check_region_ = region;
  last_check_instances_ = scene.total;
  s.samples_x = pc.samples_x;
  s.samples_y = pc.samples_y;
  if (image.bytes != 0) {
    AddBulk(slot, Bulk::What::kImage, 0, 0, {image.offset, pc.samples_x * pc.samples_y * 8});
    work_alloc_.Free(image, frame_);
  }
  // Readbacks: the timings, the record, the image.
  for (size_t i = 0; i < work.timings.size() && i < kMaxTimings; ++i) {
    list->ResolveQueryData(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, work.timings[i].first, 2, readback_,
                           uint64_t{slot} * survey::kRecordStride + kTimingOffset + 16 * i);
    s.timing_kinds.push_back(work.timings[i].second);
  }
  Use(list, survey_, &work.survey, ListWork::State::kCopySource);
  list->CopyBufferRegion(readback_, uint64_t{slot} * survey::kRecordStride, survey_,
                         uint64_t{slot} * survey::kRecordStride, survey::kRecordBytes);
  for (const Bulk& b : s.bulk) {
    Use(list, work_, &work.work, ListWork::State::kCopySource);
    list->CopyBufferRegion(bulk_, b.readback.offset, work_, b.source_offset, b.readback.bytes);
  }
  ReturnToCommon(list, &work);
  if (FAILED(list->Close())) {
    ResetLocked(&work);  // the slots, their readbacks and the scene's table region
    return;
  }
  ID3D12CommandList* lists[] = {list};
  queue->ExecuteCommandLists(1, lists);
  for (const uint32_t r : work.records) {  // the check's, and the scene's when it built one
    slots_[r].state = SlotState::kSubmitted;
    slots_[r].queue = queue;
    q.submitted.push_back(r);
  }
  check_allocator_queues_[a] = queue;
  check_allocator_values_[a] = q.value + 1;  // signalled below, at this present
  check_recorded_ = true;
  ++(own ? stats_.checks_own_scene : stats_.checks_sun_scene);
}

// Every frame (stage 2; until then only the check's frame): every character and prop drawn in this list gets its
// instances in this list's block of the draw ring, from its section kept across frames (Section): a new one, or
// one due to be built again, gets its geometry (draw_geometry.hlsl, skinned for a character) and a BLAS built now; a
// character's other frames skin it again into its triangles and refit its BLAS in place; a prop's keep it. The scene
// of a view (RecordScene) takes the blocks of the lists submitted with that view.
void Manager::ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (work->draws.empty()) return;
  const CpuTimer cpu(&stats_.cpu_ns[kCpuDraws]);
  std::vector<DrawRecord> records;
  records.swap(work->draws);
  const auto occurrences = [&](const DrawRecord& d) -> std::unordered_map<uint64_t, uint32_t>& {
    const uint64_t view = d.view_key != 0 ? d.view_key : (frame_ | (1ull << 63));
    for (Occurrences& o : occurrence_views_)
      if (o.view_key == view) return o.counts;
    if (occurrence_views_.size() >= 4) occurrence_views_.erase(occurrence_views_.begin());
    occurrence_views_.push_back({view, {}});
    return occurrence_views_.back().counts;
  };
  uint32_t list_instances = 0;
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) return;
  // This list's record: its counters and timings, and what marks the BLAS builds it records (Section::build_slot).
  const uint32_t slot = AllocateSlot(Purpose::kDraws);
  if (slot == kSlots) {
    stats_.draws_no_room += records.size();
    list4->Release();
    return;
  }
  // The view of the list's draws (its first draw's: a pass of one view); draws of another view are left out.
  const uint64_t list_view_key = records.front().view_key;
  const uint32_t list_view_frame = records.front().view_frame;
  enum class Work : uint8_t { kKeep, kBuild, kRefit };
  struct Item {
    const DrawRecord* d;
    Section* s;
    uint64_t key = 0;
    Work work = Work::kKeep;
    uint32_t triangles = 0, instance_first = 0;
    uint32_t mask_record = 0, copy_slot = kNoWord;  // masked: its mask's record; the mask's copy due in this list
    bool prior = false;   // refits or places the section's prior BLAS (its last build's list is not submitted)
    bool opaque = true;   // its BLAS's opacity: its instance's ID names a mesh record when it is not
    bool fresh = false;   // its BLAS range was allocated in this list (never used by the GPU yet)
    DrawMask* mask = nullptr;                        // masked: its mask in the pool
    Range scratch;
    std::vector<accel::SoupGeometry> geometries;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  };
  std::vector<Item> items;
  items.reserve(records.size());
  const D3D12_GPU_VIRTUAL_ADDRESS soup_va = soup_->GetGPUVirtualAddress(), blas_va = blas_->GetGPUVirtualAddress();
  uint32_t copies = 0;
  for (const DrawRecord& d : records) {
    const uint32_t triangles = d.geometry.index_count / 3;
    const uint32_t instances = d.skinned ? 1 : d.instance_count;
    if (triangles == 0 || instances == 0) continue;
    if (d.view_key != list_view_key) {
      ++stats_.draws_other_view;
      continue;
    }
    if (list_instances + instances > kMaxDrawInstances) {
      ++stats_.draws_no_room;
      continue;
    }
    Item it;
    it.d = &d;
    it.triangles = triangles;
    // A masked section's mask: its pool slot (its copy, when new or due again, is planned once the draw is taken).
    // A mask never copied yet stays opaque this time.
    if (d.masked && d.geometry.uvs != 0 && d.geometry.uv_stride != 0) {
      auto m = draw_masks_.find(d.section);
      if (m == draw_masks_.end() && draw_masks_.size() < kMaxDrawMasks) {
        Range pool;
        if (mask_alloc_.Allocate(256, &pool)) m = draw_masks_.emplace(d.section, DrawMask{pool.offset / 256, 0}).first;
      }
      if (m == draw_masks_.end()) {
        ++stats_.draw_masks_no_room;
      } else {
        it.mask = &m->second;
        if (m->second.copied != 0)
          it.mask_record = 0xC0000000u | (draws::kMaskGrid - 1) << 21 | (draws::kMaskGrid - 1) << 12 |
                           (m->second.slot & 0xFFFu);
      }
    }
    // Its section.
    uint64_t key = d.section;
    if (d.skinned) {
      const uint32_t before = occurrences(d)[d.section]++;
      key = (d.section ^ (0x9E3779B97F4A7C15ull * (uint64_t{before} + 1))) * 0xBF58476D1CE4E5B9ull;
    }
    Section& s = sections_[key];
    s.last = draw_frames_;
    // A masked section's mesh record (alpha.hlsli), one for as long as the section is kept.
    if (it.mask_record != 0 && s.record.bytes == 0 && !records_alloc_.Allocate(8, &s.record)) {
      ++stats_.draw_masks_no_room;
      it.mask_record = 0;
    }
    const bool opaque = it.mask_record == 0;
    const bool changed = s.built == 0 || s.triangles != triangles || s.skinned != d.skinned || s.opaque != opaque;
    const bool due = frame_ >= s.rebuild;
    // A BLAS that a list not yet submitted builds: that list may run on the GPU after this one (lists of two frames
    // close interleaved), so this one keeps to the BLAS before that build (Section::prior) when it is of this draw's
    // shape, and leaves the section out otherwise (one frame without it).
    const bool pending = s.build_slot != kNoWord && s.build_slot != slot && slots_[s.build_slot].use == s.build_use &&
                         slots_[s.build_slot].state == SlotState::kRecorded;
    if (!pending && s.prior.bytes != 0) {  // the build's list is submitted: no list takes the prior any more
      blas_alloc_.Free(s.prior, frame_);
      s.prior = Range{};
    }
    if (pending && (s.prior.bytes == 0 || s.prior_triangles != triangles || s.prior_opaque != opaque ||
                    s.skinned != d.skinned)) {
      ++stats_.sections_pending;
      continue;
    }
    it.prior = pending;
    const bool budget = builds_this_frame_ < settings_.blas_builds_per_frame &&
                        triangles_this_frame_ + triangles <= settings_.blas_triangles_per_frame;
    if (!it.prior && changed && !budget && builds_this_frame_ != 0) {  // no BLAS of this shape: it waits a frame
      ++stats_.sections_waiting;
      continue;
    }
    it.opaque = opaque;
    it.work = it.prior ? (d.skinned ? Work::kRefit : Work::kKeep)
              : changed || (due && budget) ? Work::kBuild
              : d.skinned ? Work::kRefit
                          : Work::kKeep;
    // Its BLAS's inputs: a character's allows updates; a masked one is not opaque (its candidates test the mask).
    if (it.work != Work::kKeep) {
      if (it.work == Work::kBuild && s.soup.bytes < triangles) {
        if (s.soup.bytes != 0) soup_alloc_.Free(s.soup, frame_);
        s.soup = Range{};
        if (!soup_alloc_.Allocate(triangles, &s.soup)) {
          ++stats_.draws_no_room;
          s.built = 0;
          continue;
        }
      }
      it.geometries = {{soup_va + uint64_t{s.soup.offset} * 36, triangles}};
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags =
          d.skinned ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                          D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD
                    : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
      it.inputs = accel::BlasInputs(it.geometries, &it.descs, flags,
                                    opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
      // The sizes depend on the triangle count and the flags alone (one geometry): asked once per triple.
      const uint64_t prebuild_key = uint64_t{triangles} * 4 + (opaque ? 0 : 1) + (d.skinned ? 2 : 0);
      auto known = draw_prebuilds_.find(prebuild_key);
      if (known == draw_prebuilds_.end()) {
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
        device5_->GetRaytracingAccelerationStructurePrebuildInfo(&it.inputs, &info);
        known = draw_prebuilds_.emplace(prebuild_key, info).first;
      }
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO& info = known->second;
      // Built again: into a range of its own, the BLAS before kept as the prior for the lists that close before this
      // one is submitted (instances written before also keep a BLAS of their own opacity, as their IDs say). Built
      // first (or after a failed build): into its range when that is big enough (no list takes it meanwhile).
      if (it.work == Work::kBuild) {
        if (s.built != 0 && s.blas.bytes != 0) {
          if (s.prior.bytes != 0) blas_alloc_.Free(s.prior, frame_);
          s.prior = s.blas;
          s.prior_opaque = s.opaque;
          s.prior_triangles = s.triangles;
          s.blas = Range{};
        } else if (s.blas.bytes != 0 && s.blas.bytes < info.ResultDataMaxSizeInBytes) {
          blas_alloc_.Free(s.blas, frame_);
          s.blas = Range{};
        }
        if (s.blas.bytes == 0) {
          if (info.ResultDataMaxSizeInBytes > blas_bytes_ ||
              !blas_alloc_.Allocate(static_cast<uint32_t>(info.ResultDataMaxSizeInBytes), &s.blas)) {
            ++stats_.draws_no_room;
            UndoBuild(s, false);
            continue;
          }
          it.fresh = true;
        }
      }
      const uint64_t scratch = it.work == Work::kBuild ? info.ScratchDataSizeInBytes : info.UpdateScratchDataSizeInBytes;
      if (scratch > scratch_bytes_ || !scratch_alloc_.Allocate(static_cast<uint32_t>(std::max<uint64_t>(scratch, 256)),
                                                               &it.scratch)) {
        ++stats_.draws_no_room;
        if (it.work == Work::kBuild) UndoBuild(s, it.fresh);  // built when there is room
        continue;
      }
      if (it.work == Work::kBuild) {
        ++builds_this_frame_;
        triangles_this_frame_ += triangles;
        const uint64_t period = d.skinned ? std::max<uint32_t>(settings_.character_rebuild_frames, 1) : kPropRefreshFrames;
        // Spread over the period by the section's key, so that sections first seen together are not rebuilt together.
        s.rebuild = frame_ + period + (s.built == 0 ? (key >> 17) % period : 0);
        s.built = frame_;
        s.build_slot = slot;
        s.build_use = slots_[slot].use;
        s.triangles = triangles;
        s.skinned = d.skinned;
        s.opaque = opaque;
      }
    } else if ((it.prior ? s.prior : s.blas).bytes == 0) {
      continue;  // never built
    }
    stats_.sections_prior += it.prior;
    it.s = &s;
    it.key = key;
    // Its mask's copy, when due (the slot's bits are read only by records written after it).
    if (it.mask != nullptr && (it.mask->copied == 0 || frame_ - it.mask->copied >= kDrawMaskRefresh) &&
        copies < kDrawMaskCopiesPerList) {
      it.copy_slot = it.mask->slot;
      it.mask->copied = frame_;
      ++copies;
    }
    it.instance_first = list_instances;
    list_instances += instances;
    items.push_back(std::move(it));
  }
  // This list's block of the draw ring (a ring that went round within 8 frames is not reused: no room).
  uint32_t block = 0;
  bool ring_full = false;
  if (list_instances != 0) {
    if (draw_ring_next_ + list_instances > kDrawRing) {
      ring_full = frame_ - draw_ring_lap_ < kDrawBlockPresents;
      if (!ring_full) {
        draw_ring_next_ = 0;
        draw_ring_lap_ = frame_;
      }
    }
    block = draw_ring_next_;
  }
  // The counters of the sections whose geometry runs here.
  uint32_t geometry_items = 0;
  for (const Item& it : items) geometry_items += it.work != Work::kKeep;
  Range counters;
  if (items.empty() || ring_full || (geometry_items != 0 && !work_alloc_.Allocate(16 * geometry_items, &counters))) {
    for (Item& it : items) {
      scratch_alloc_.FreeNow(it.scratch);
      if (it.work == Work::kBuild) UndoBuild(*it.s, it.fresh);  // its BLAS was not built: built again next time
    }
    slots_[slot].state = SlotState::kFree;
    stats_.draws_no_room += items.size();
    for (const Item& it : items)  // their copies were not recorded: due again
      if (it.copy_slot != kNoWord)
        for (auto& [section, m] : draw_masks_)
          if (m.slot == it.copy_slot && m.copied == frame_) m.copied = 0;
    list4->Release();
    return;
  }
  for (Item& it : items) it.inputs.pGeometryDescs = it.descs.data();  // the items moved
  const uint32_t timing = BeginTiming(list);
  // The geometry: counters cleared, then a pass per section through the game's heap of its descriptors.
  Use(list, work_, &work->work, ListWork::State::kUav);
  Use(list, soup_, &work->soup, ListWork::State::kUav);
  const D3D12_GPU_VIRTUAL_ADDRESS work_va = work_->GetGPUVirtualAddress();
  ID3D12DescriptorHeap* bound = nullptr;
  if (geometry_items != 0) {
    draws::RecordClearCounters(list, work_va, counters.offset, 4 * geometry_items);
    compute::UavBarrier(list);
  }
  uint32_t counter = 0;
  for (const Item& it : items) {
    if (it.work == Work::kKeep) continue;
    if (it.d->heap != nullptr && it.d->heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {it.d->heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = it.d->heap;
    }
    draws::Outputs out;
    out.soup = soup_va;
    if (it.mask_record != 0) {
      Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
      out.soup_uv = soup_uv_->GetGPUVirtualAddress();
    }
    out.soup_first = it.s->soup.offset;
    out.soup_triangles = soup_triangles_;
    out.counters = work_va;
    out.counters_offset = counters.offset + 16 * counter++;
    draws::RecordGeometry(list, it.d->geometry, out);
  }
  // Masks due, through the same heaps.
  for (const Item& it : items) {
    if (it.copy_slot == kNoWord) continue;
    if (it.d->heap != nullptr && it.d->heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {it.d->heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = it.d->heap;
    }
    Use(list, masks_, &work->masks, ListWork::State::kUav);
    draws::RecordCopyMask(list, it.d->mask, masks_->GetGPUVirtualAddress(), it.copy_slot);
    ++stats_.draw_masks_copied;
  }
  // The BLASes: built, or refit in place.
  Use(list, soup_, &work->soup, ListWork::State::kRead);
  for (const Item& it : items) {
    if (it.work == Work::kKeep) continue;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    desc.DestAccelerationStructureData = blas_va + (it.prior ? it.s->prior : it.s->blas).offset;
    desc.Inputs = it.inputs;
    if (it.work == Work::kRefit) {
      desc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
      desc.SourceAccelerationStructureData = desc.DestAccelerationStructureData;
    }
    desc.ScratchAccelerationStructureData = scratch_->GetGPUVirtualAddress() + it.scratch.offset;
    list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
  }
  list4->Release();
  compute::UavBarrier(list);
  // The instances, in this list's block.
  Use(list, draw_instances_, &work->draw_instances, ListWork::State::kUav);
  draw_ring_next_ = block + list_instances;
  work->draw_first = block;
  work->draw_count = list_instances;
  work->draw_view_key = list_view_key;
  work->draw_view_frame = list_view_frame;
  uint64_t triangles = 0;
  for (const Item& it : items) {
    const DrawRecord& d = *it.d;
    if (d.heap != nullptr && d.heap != bound) {
      ID3D12DescriptorHeap* heaps[] = {d.heap};
      list->SetDescriptorHeaps(1, heaps);
      bound = d.heap;
    }
    draws::Instances in;
    in.instances = draw_instances_->GetGPUVirtualAddress();
    in.first = block + it.instance_first;
    in.blas = blas_va + (it.prior ? it.s->prior : it.s->blas).offset;
    in.id = 0x800000u | ((block + it.instance_first) & 0x7FFFFFu);  // no mesh record (alpha.hlsli, kAlphaNoRecord)
    in.mask = d.casts ? draws::kAllInstances : draws::kAllInstances & ~draws::kCasters;
    if (!it.opaque && it.mask_record != 0) {  // its ID names its mesh record, which its instance pass writes
      Use(list, records_, &work->mesh_records, ListWork::State::kUav);
      in.id = it.s->record.offset / 8;
      in.records = records_->GetGPUVirtualAddress();
      in.soup_first = it.s->soup.offset;
      in.mask_record = it.mask_record;
      ++stats_.draws_masked;
    }
    in.view = d.view;
    if (d.skinned) {
      in.primitive = d.primitive;
      draws::RecordCharacterInstance(list, in);
    } else {
      in.ids = d.ids;
      in.id_stride = d.id_stride;
      in.id_bytes = d.id_bytes;
      in.count = d.instance_count;
      in.scene = d.scene;
      draws::RecordPropInstances(list, in);
    }
    triangles += it.triangles;
    stats_.sections_built += it.work == Work::kBuild;
    stats_.sections_refit += it.work == Work::kRefit;
    stats_.sections_kept += it.work == Work::kKeep;
  }
  EndTiming(list, work, timing, kDraws);
  for (const Item& it : items) scratch_alloc_.Free(it.scratch, frame_);
  // Exactly the counters: the allocation is rounded up to 256 bytes, and what lies past them is stale.
  if (geometry_items != 0) {
    AddBulk(slot, Bulk::What::kDrawCounters, 0, 0, {counters.offset, 16 * geometry_items});
    work_alloc_.Free(counters, frame_);
  }
  slots_[slot].check_groups = static_cast<uint32_t>(items.size());
  for (const Item& it : items)
    if (it.work == Work::kBuild) slots_[slot].sections.push_back(it.key);  // undone if the list never runs
  work->records.push_back(slot);
  stats_.draws += items.size();
  stats_.draw_geometry += geometry_items;
  stats_.draw_triangles += triangles;
}

void Manager::UndoBuild(Section& s, bool fresh) {
  if (fresh && s.blas.bytes != 0) {
    blas_alloc_.FreeNow(s.blas);
    s.blas = Range{};
  }
  if (s.prior.bytes != 0) {
    blas_alloc_.Free(s.prior, frame_);
    s.prior = Range{};
  }
  s.built = 0;
  s.build_slot = kNoWord;
}

// Sections not drawn in the last kSectionUnseenFrames frames whose draws were processed (draw_frames_): their
// triangles, BLAS and record freed (after the quarantine).
void Manager::DropSections() {
  for (auto it = sections_.begin(); it != sections_.end();) {
    Section& s = it->second;
    if (draw_frames_ - s.last <= kSectionUnseenFrames) {
      ++it;
      continue;
    }
    if (s.soup.bytes != 0) soup_alloc_.Free(s.soup, frame_);
    if (s.blas.bytes != 0) blas_alloc_.Free(s.blas, frame_);
    if (s.prior.bytes != 0) blas_alloc_.Free(s.prior, frame_);
    if (s.record.bytes != 0) records_alloc_.Free(s.record, frame_);
    ++stats_.sections_dropped;
    it = sections_.erase(it);
  }
}

// The scene of a view (stage 2), recorded in `list` into the next region of scene_instances_ and its TLAS:
//   - the environment's instances (group_instances.hlsl) placed with `view`, a View constant buffer of that view (the
//     translated world they are in), and `globals`, a base pass $Globals (MassiveEnvironmentOrigin); the BLAS tables
//     the CPU writes for them in a region of scene_tables_, given back once the GPU is done with the list (its scene
//     slot read back) or when the list never runs;
//   - then the character and prop instances of the lists submitted with this view (their blocks of the draw ring,
//     written in those lists), copied after them;
//   - then the TLAS.
// What it reads must be done on the GPU before `list` runs: the view's lists are submitted to the queue `list` goes to.
// The scene's slot goes into work->records. Its region; kSceneRegions, with why, when nothing was recorded.
uint32_t Manager::RecordScene(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                              D3D12_GPU_VIRTUAL_ADDRESS globals, uint64_t view_key, uint8_t timing_kind,
                              std::string* why) {
  if (scene_instances_ == nullptr) {
    *why = "no scene buffers";
    return kSceneRegions;
  }
  if (free_table_regions_.empty()) {
    ++stats_.scene_no_tables;
    *why = "no free table region (the GPU is far behind)";
    return kSceneRegions;
  }
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) {
    *why = "no ray tracing command list";
    return kSceneRegions;
  }
  const uint32_t slot = AllocateSlot(Purpose::kScene);  // the list's submission and completion, and the timing
  if (slot == kSlots) {
    list4->Release();
    *why = "no record slot";
    return kSceneRegions;
  }
  const uint32_t tr = free_table_regions_.back();
  free_table_regions_.pop_back();
  slots_[slot].table_region = tr;
  work->records.push_back(slot);
  const uint32_t region = scene_next_;
  scene_next_ = (scene_next_ + 1) % kSceneRegions;
  const uint32_t timing = BeginTiming(list);
  const uint32_t first = region * scene_capacity_;
  // The environment's instances: every group with a complete generation, an origin and its control points.
  struct Item {
    const Group* g;
    uint32_t first_instance, table_offset;
  };
  std::vector<Item> items;
  uint32_t environment = 0, table_bytes = 0;
  if (globals != 0) {
    for (auto& [fp, g] : groups_) {
      const Generation& a = g.active;
      if (a.stage != Stage::kComplete || !g.has_origin || g.copies[kC][0].bytes == 0 || a.blas_addresses.empty())
        continue;
      const uint32_t cps = g.counts[kC][0];
      const uint32_t table = static_cast<uint32_t>(a.blas_addresses.size() * 16);
      if (environment + cps > settings_.max_instances || table_bytes + table > kTableHalf) continue;
      items.push_back({&g, environment, table_bytes});
      environment += cps;
      table_bytes += (table + 255) & ~255u;
    }
  } else {
    ++stats_.scene_no_globals;
  }
  if (!items.empty()) {
    // Per prefab: its BLAS, its first mesh record and its mesh count (no records yet: none, so forced opaque).
    uint8_t* tables = scene_tables_bytes_ + size_t{tr} * kTableHalf;
    for (const Item& it : items) {
      const Generation& a = it.g->active;
      const bool with_records = a.records_masks != kNoWord;
      for (size_t p = 0; p < a.blas_addresses.size(); ++p) {
        const std::pair<uint32_t, uint32_t> meshes =
            with_records && p < it.g->prefabs.size() ? it.g->prefabs[p] : std::pair<uint32_t, uint32_t>{1, 0};
        const uint32_t entry[4] = {static_cast<uint32_t>(a.blas_addresses[p]),
                                   static_cast<uint32_t>(a.blas_addresses[p] >> 32), a.records.offset / 8 + meshes.first,
                                   meshes.first <= meshes.second ? meshes.second - meshes.first + 1 : 0};
        memcpy(tables + it.table_offset + 16 * p, entry, 16);
      }
    }
    const D3D12_GPU_VIRTUAL_ADDRESS tables_va = scene_tables_->GetGPUVirtualAddress() + uint64_t{tr} * kTableHalf;
    Use(list, copies_, &work->copies, ListWork::State::kRead);
    Use(list, scene_instances_, &work->scene_instances, ListWork::State::kUav);
    Use(list, records_, &work->mesh_records, ListWork::State::kRead);
    list->SetComputeRootSignature(instance_root_);
    list->SetPipelineState(instance_pso_);
    list->SetComputeRootUnorderedAccessView(2, scene_instances_->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(6, records_->GetGPUVirtualAddress());
    list->SetComputeRootConstantBufferView(3, globals);
    list->SetComputeRootConstantBufferView(4, view);
    for (const Item& it : items) {
      const Group& g = *it.g;
      list->SetComputeRootShaderResourceView(0, copies_->GetGPUVirtualAddress() + g.copies[kC][0].offset);
      list->SetComputeRootShaderResourceView(1, tables_va + it.table_offset);
      const uint32_t constants[8] = {g.counts[kC][0],          static_cast<uint32_t>(g.active.blas_addresses.size()),
                                     first + it.first_instance, first + settings_.max_instances,
                                     Bits(g.origin[0]),         Bits(g.origin[1]),
                                     Bits(g.origin[2]),         kRecords};
      list->SetComputeRoot32BitConstants(5, 8, constants, 0);
      list->Dispatch((g.counts[kC][0] + 63) / 64, 1, 1);
    }
    ++stats_.scene_environments;
  }
  // The characters and props of the lists submitted with this view (blocks still alive: not yet written over).
  uint32_t total = environment;
  for (const DrawBlock& b : draw_blocks_) {
    if (b.view_key != view_key || b.count == 0 || total + b.count > scene_capacity_ ||
        frame_ - b.submitted >= kDrawBlockPresents)
      continue;
    Use(list, scene_instances_, &work->scene_instances, ListWork::State::kCopyDest);
    Use(list, draw_instances_, &work->draw_instances, ListWork::State::kCopySource);
    list->CopyBufferRegion(scene_instances_, (uint64_t{first} + total) * 64, draw_instances_, uint64_t{b.first} * 64,
                           uint64_t{b.count} * 64);
    total += b.count;
  }
  Use(list, scene_instances_, &work->scene_instances, ListWork::State::kRead);
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
  desc.DestAccelerationStructureData = scene_tlas_[region]->GetGPUVirtualAddress();
  desc.Inputs = accel::TlasInputs(scene_instances_->GetGPUVirtualAddress() + uint64_t{first} * 64, total);
  desc.ScratchAccelerationStructureData = scene_tlas_scratch_->GetGPUVirtualAddress();
  list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
  list4->Release();
  compute::UavBarrier(list);  // the TLAS, before the rays
  EndTiming(list, work, timing, timing_kind);
  scenes_[region] = {view_key, environment, total - environment, total, static_cast<uint32_t>(items.size()), slot,
                     slots_[slot].use, frame_};
  ++stats_.scene_tlases;
  return region;
}

// At the sun's draw (stage 2), in the game's lighting list, before our pass: the scene of the draw's view, built here
// (RecordScene, with the sun's own View and the $Globals of the last base pass list submitted) the first time it is
// asked for, because everything it reads is done by then on the GPU: every list submitted before this one (the frame's
// base pass lists, environment and characters; Unreal's RHI thread submits them before it records the lighting) runs
// first on the queue. A compute pass in the game's list: the caller puts the game's compute state and pipeline back.
bool Manager::AtSunDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                        uint64_t view_key, SceneView* scene, std::string* why) {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuSun]);
  if (readback_bytes_ == nullptr || !settings_.frame_scene || !scene_on_ || scene_instances_ == nullptr) {
    *why = "no scene every frame";
    return false;
  }
  if (view_key == 0) {
    *why = "its View could not be read";
    return false;
  }
  // The view's scene when an earlier sun's draw built it (another directional light of the view) in this list or in a
  // list already submitted (which runs before this one); else a new one.
  uint32_t region = kSceneRegions;
  for (uint32_t r = 0; r < kSceneRegions; ++r) {
    const Scene& sc = scenes_[r];
    if (sc.view_key != view_key) continue;
    const bool here = sc.record < kSlots && slots_[sc.record].use == sc.record_use &&
                      std::find(work->records.begin(), work->records.end(), sc.record) != work->records.end();
    if (here || Submitted(sc.record, sc.record_use)) region = r;
  }
  if (region == kSceneRegions) {
    region = RecordScene(list, work, view, env_globals_, view_key, kScene, why);
    if (region == kSceneRegions) return false;
  }
  Use(list, records_, &work->mesh_records, ListWork::State::kReadPixel);
  Use(list, soup_uv_, &work->soup_uv, ListWork::State::kReadPixel);
  Use(list, masks_, &work->masks, ListWork::State::kReadPixel);
  scene->tlas = scene_tlas_[region]->GetGPUVirtualAddress();
  scene->records = records_->GetGPUVirtualAddress();
  scene->uv_soup = soup_uv_->GetGPUVirtualAddress();
  scene->masks = masks_->GetGPUVirtualAddress();
  scene->instances = scenes_[region].total;
  // The pass's timing (ended in AtSunPassDone), in a record of this list.
  if (work->records.empty()) {
    const uint32_t slot = AllocateSlot(Purpose::kScene);
    if (slot != kSlots) work->records.push_back(slot);
  }
  work->sun_timing = work->records.empty() ? kNoWord : BeginTiming(list);
  return true;
}

void Manager::AtSunPassDone(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (work->sun_timing == kNoWord) return;
  EndTiming(list, work, work->sun_timing, kSunPass);
  work->sun_timing = kNoWord;
}

void Manager::AtClose(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuClose]);
  if (readback_bytes_ == nullptr) return;
  // 1. The base pass surveys, with the building generations' size and decode requests (when they or the survey of
  // every dispatch are due; for the other work below a close is enough).
  ID3D12DescriptorHeap* bound = nullptr;
  uint32_t timing = kNoWord;
  for (size_t b = 0; base_surveys_ && b < work->bases.size(); ++b) {
    const ListWork::Base& base = work->bases[b];
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) break;
    if (timing == kNoWord) timing = BeginTiming(list);
    Slot& s = slots_[slot];
    s.kind = PassKind::kBase;
    uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
    uint32_t max_meshes = 0, max_entries = 0;
    for (auto& [fp, g] : groups_) {
      const Generation& n = g.next;
      const survey::DecodeRequest* r = n.stage == Stage::kSize && n.size.mode == 1     ? &n.size
                                       : n.stage == Stage::kDecode && n.decode.mode == 2 ? &n.decode
                                                                                         : nullptr;
      if (r == nullptr || s.requests.size() == survey::kMaxRequests) continue;
      // A size goes in only with the read of its triangle counts (read in the same list, after it).
      if (r->mode == 1 &&
          !AddBulk(slot, Bulk::What::kTriangles, fp, n.serial, {n.mesh_triangles.offset, 4 * r->mesh_count}))
        continue;
      survey::WriteDecodeRequest(requests + s.requests.size() * survey::kRequestBytes, *r);
      s.requests.push_back({fp, r->ticket});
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
    if (!s.requests.empty()) {
      Use(list, soup_, &work->soup, ListWork::State::kUav);
      Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
    }
    survey::Outputs out;
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = work_->GetGPUVirtualAddress();
    out.arena_bytes = work_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
    out.request_count = static_cast<uint32_t>(s.requests.size());
    if (!s.requests.empty()) {
      out.soup = soup_->GetGPUVirtualAddress();
      out.soup_uv = soup_uv_->GetGPUVirtualAddress();
      out.soup_triangles = soup_triangles_;
      out.max_meshes = max_meshes;
      out.max_entries = max_entries;
    }
    survey::Record(list, base.game, out);
    work->records.push_back(slot);
    ++stats_.surveys[kB];
  }
  EndTiming(list, work, timing, kBaseSurveys);
  RecordMasks(list, work);
  work->masked.clear();
  RecordRecords(list, work);
  // 2. Cuts due; prefab reads due (read with the records below).
  timing = kNoWord;
  uint32_t read_slot = kSlots;
  for (auto& [fp, g] : groups_) {
    const bool copied = g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
    if (copied && g.next.stage == Stage::kCopying) {
      if (timing == kNoWord) timing = BeginTiming(list);
      RecordCut(list, g, work);
    }
    if (!g.copy[kC].done || g.prefabs_requested) continue;
    if (g.counts[kC][1] == 0) {  // no prefabs
      g.prefabs_requested = g.prefabs_known = true;
      g.prefabs.clear();
      continue;
    }
    if (read_slot == kSlots) {
      read_slot = AllocateSlot(Purpose::kSurvey);  // a record with no survey: kind none
      if (read_slot == kSlots) continue;
      work->records.push_back(read_slot);
    }
    if (AddBulk(read_slot, Bulk::What::kPrefabs, fp, 0, {g.copies[kC][1].offset, g.counts[kC][1] * 144}))
      g.prefabs_requested = true;
  }
  EndTiming(list, work, timing, kCuts);
  // 3. BLAS builds due; the characters and props of the check's frame; 4. the check's sample.
  RecordBlas(list, work);
  ProcessDraws(list, work);
  // The sample only in a frame whose characters and props are being recorded (wanted since the last present): the
  // check is asked for between presents, so the frame after the request has none yet.
  if (check_wanted_ && !check_recorded_ && draws_wanted_ && work->depth.depth != nullptr && work->depth.view != 0 &&
      work->depth.globals != 0) {
    if (work->depth_touched)
      ++stats_.check_skipped_touched;
    else
      RecordSample(list, work);
  }
  work->bases.clear();
  if (work->records.empty()) {
    ReturnToCommon(list, work);
    return;
  }
  // 5. Readbacks: the timings into the list's first record, the records, then the range reads.
  Slot& first = slots_[work->records[0]];
  for (size_t i = 0; i < work->timings.size() && i < kMaxTimings; ++i) {
    list->ResolveQueryData(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, work->timings[i].first, 2, readback_,
                           uint64_t{work->records[0]} * survey::kRecordStride + kTimingOffset + 16 * i);
    first.timing_kinds.push_back(work->timings[i].second);
  }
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
  ReturnToCommon(list, work);
}

void Manager::ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work) {
  const std::pair<ID3D12Resource*, ListWork::State*> tracked[] = {
      {survey_, &work->survey},          {copies_, &work->copies},
      {work_, &work->work},              {soup_, &work->soup},
      {soup_uv_, &work->soup_uv},        {masks_, &work->masks},
      {records_, &work->mesh_records},
      {scene_instances_, &work->scene_instances}, {draw_instances_, &work->draw_instances}};
  D3D12_RESOURCE_BARRIER barriers[std::size(tracked)] = {};
  UINT count = 0;
  for (const auto& [resource, state] : tracked) {
    if (resource == nullptr || *state == ListWork::State::kCommon) continue;
    D3D12_RESOURCE_BARRIER& b = barriers[count++];
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = Native(*state);
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    *state = ListWork::State::kCommon;
  }
  if (count != 0) list->ResourceBarrier(count, barriers);
}

void Manager::AtExecute(ID3D12CommandQueue* queue, ListWork* work) {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuSubmit]);
  // Stage 2, frames and views by the View's contents: this list's characters and props with their view, for that
  // view's scene (built at a sun's draw recorded after this submission, or by the check); the newest View frame index
  // submitted (the check's: is its frame's sun's draw past?); the base pass's $Globals (the environment's origin); the
  // queue of the check's sample.
  const auto newer = [&](uint32_t f) {
    if (f == kNoWord) return;
    if (!view_frame_known_ || static_cast<int32_t>(f - newest_view_frame_) > 0) newest_view_frame_ = f;
    view_frame_known_ = true;
  };
  newer(work->depth.view_frame);
  if (work->draw_count != 0 && work->draw_view_key != 0) {
    newer(work->draw_view_frame);
    for (const Scene& sc : scenes_) {
      if (sc.view_key != work->draw_view_key) continue;
      ++stats_.late_draw_lists;  // its scene is built: not in it
      if (late_notes_ < kLateNotesPerWindow) {  // what it is, to find why
        ++late_notes_;
        char line[400];
        snprintf(line, sizeof(line),
                 "Late list: %u character and prop instances of frame %u (%s), submitted %llu presents after its "
                 "view's scene was built with %u of them; the newest frame index submitted %u.",
                 work->draw_count, work->draw_view_frame,
                 work->depth.globals != 0 ? "with a base pass dispatch" : "no base pass dispatch",
                 static_cast<unsigned long long>(frame_ - sc.built), sc.draws, newest_view_frame_);
        Note(line);
      }
    }
    draw_blocks_.push_back({work->draw_first, work->draw_count, work->draw_view_key, frame_});
    std::erase_if(draw_blocks_, [&](const DrawBlock& b) { return frame_ - b.submitted >= kDrawBlockPresents; });
    if (draw_blocks_.size() > kMaxDrawBlocks)
      draw_blocks_.erase(draw_blocks_.begin(), draw_blocks_.begin() + (draw_blocks_.size() - kMaxDrawBlocks));
  }
  if (work->depth.globals != 0) env_globals_ = work->depth.globals;
  if (work->check_sampled && pending_check_.sampled) {
    pending_check_.queue = queue;
    pending_check_.submitted_frame = frame_;
  }
  if (!work->records.empty()) {
    Queue& q = queues_[queue];
    if (q.frequency == 0 && FAILED(queue->GetTimestampFrequency(&q.frequency))) q.frequency = 0;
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
  ResetLocked(work);
}

// The work of a list that will not run (reset or destroyed without being submitted, never submitted, or our own list
// that failed): its records freed, and what it would have done planned again.
void Manager::ResetLocked(ListWork* work) {
  if (work->check_sampled && pending_check_.sampled) {  // its sample never runs
    pending_check_ = PendingCheck{};
    check_recorded_ = false;
  }
  for (const uint32_t slot : work->records) {
    Slot& s = slots_[slot];
    if (s.state != SlotState::kRecorded) continue;
    // Work that will not run: record it again later.
    if (s.purpose == Purpose::kCut) {
      const auto it = groups_.find(s.fingerprint);
      if (it != groups_.end() && it->second.next.serial == s.serial && it->second.next.stage == Stage::kCut)
        Enter(it->second.next, Stage::kCopying);
    } else if (s.purpose == Purpose::kBlas) {
      for (const Range& r : s.scratch) scratch_alloc_.FreeNow(r);
      for (const BlasBuild& b : s.builds) {
        const auto it = groups_.find(b.fingerprint);
        if (it == groups_.end()) continue;
        Generation& n = it->second.next;
        if (n.serial != b.serial || b.prefab >= n.prefabs.size() || n.prefabs[b.prefab] != PrefabState::kRecorded)
          continue;
        blas_alloc_.Free(n.blas[b.prefab], frame_);
        n.blas[b.prefab] = Range{};
        n.blas_addresses[b.prefab] = 0;
        n.prefabs[b.prefab] = PrefabState::kWanted;
        ++n.unrecorded;
        n.cursor = std::min(n.cursor, b.prefab);
      }
    } else if (s.purpose == Purpose::kCheck) {
      check_recorded_ = false;
    } else if (s.purpose == Purpose::kDraws) {
      // The BLASes it built never were: those sections go back to the BLAS before (refit by the other lists
      // meanwhile), or are built when next drawn.
      for (const uint64_t key : s.sections) {
        const auto it = sections_.find(key);
        if (it == sections_.end() || it->second.build_slot != slot || it->second.build_use != s.use) continue;
        Section& sec = it->second;
        if (sec.prior.bytes != 0) {
          blas_alloc_.FreeNow(sec.blas);  // never built: its list never ran, no other list took it
          sec.blas = sec.prior;
          sec.prior = Range{};
          sec.opaque = sec.prior_opaque;
          sec.triangles = sec.prior_triangles;
        } else {
          sec.built = 0;
        }
        sec.build_slot = kNoWord;
      }
    } else if (s.purpose == Purpose::kScene) {
      if (s.table_region != kNoWord) free_table_regions_.push_back(s.table_region);  // the GPU never read it
      for (Scene& sc : scenes_)
        if (sc.record == slot && sc.record_use == s.use) sc = Scene{};  // never built
    }
    for (const Bulk& b : s.bulk) {
      bulk_alloc_.FreeNow(b.readback);  // never copied into
      if (b.what == Bulk::What::kMaskList) {
        const auto it = groups_.find(b.fingerprint);
        if (it != groups_.end() && it->second.mask_round.ticket == b.serial) EndMaskRound(it->second, nullptr);
      }
      if (b.what == Bulk::What::kPrefabs) {
        const auto it = groups_.find(b.fingerprint);
        if (it != groups_.end() && !it->second.prefabs_known) it->second.prefabs_requested = false;
      }
    }
    s = Slot{};
  }
  work->Clear();
}

// ---------------------------------------------------------------------------------------------------------------
// Readbacks

void Manager::ProcessSurvey(Slot& s, const survey::SurveyRecord& record) {
  const int k = Index(s.kind);
  if (s.kind == PassKind::kMasked) {  // which groups it reads (it makes none: the chains do); rounds: their lists
    for (uint32_t e = 0; e < survey::kElements; ++e) {
      const survey::ElementInfo& info = record.elements[e];
      if (!info.referenced) continue;
      const auto it = groups_.find(info.fingerprint);
      if (it != groups_.end()) it->second.masked_frame = frame_;
    }
    return;
  }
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
      // Everything built from the old arrays goes: both generations (and, for the culling arrays, the prefabs).
      Note("Group " + Hex(g.fingerprint) + " changed its " + PassName(s.kind) + " arrays: copied and built again.");
      for (Range& r : g.copies[k]) {
        copies_alloc_.Free(r, frame_);
        r = Range{};
      }
      CancelCopy(g.copy[k]);
      FreeGeneration(g.next);
      FreeGeneration(g.active);
      if (s.kind == PassKind::kCulling) {
        g.prefabs_requested = g.prefabs_known = false;
        g.prefabs.clear();
      }
      ++stats_.arrays_changed;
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
      g.mips_hash = info.mips_hash;  // a difference from the copy's is rebuilt (PlanRebuilds)
      if (g.mips_hash == g.copied_mips_hash)
        g.mips_changed_frame = 0;
      else if (g.mips_changed_frame == 0)
        g.mips_changed_frame = frame_;
    }
    if (CopyMask(s.kind) != 0 && !g.copy[k].active && !g.copy[k].done &&
        PlanCopy(g, s.kind, CopyMask(s.kind)) && s.kind == PassKind::kCulling) {
      g.copied_mips_hash = info.mips_hash;
      g.mips_changed_frame = 0;
    }
  }
  for (size_t i = 0; i < s.requests.size(); ++i) {
    const auto it = groups_.find(s.requests[i].first);
    if (it == groups_.end()) continue;
    Group& g = it->second;
    const uint32_t status = record.request_status[i];
    if (s.kind != PassKind::kBase) {
      CopyRequest& r = g.copy[k];
      if (r.ticket != s.requests[i].second || !r.active || r.done) continue;  // an earlier request, or known
      if (status == survey::kCopied || status == survey::kAlreadyDone) {
        ++stats_.copies_done;
        r.done = true;
        copy_words_.Give(r.status_word, frame_);
        r.status_word = kNoWord;
      } else if (status == survey::kSizesDiffer) {
        ++stats_.sizes_differ;
      } else if (status == survey::kOutOfArena) {
        ++stats_.out_of_range;
        CancelCopy(r);  // planned again at the next survey
      }
      continue;
    }
    // Base pass: size or decode requests (1 ran here, 3 done before in another list, 4 a range out of bounds). Base
    // pass lists all run on the direct queue, so work done before is complete for what this list reads after it.
    // Sizes are taken with their triangle counts (ProcessBulk).
    if (status == 4) ++stats_.out_of_range;
    Generation& n = g.next;
    if (n.stage != Stage::kDecode || n.decode.mode != 2 || n.decode.ticket != s.requests[i].second ||
        (status != 1 && status != 3))
      continue;
    if (status == 1) memcpy(n.decode_counters, record.request_counters[i], sizeof(n.decode_counters));
    work_words_.Give(n.decode.status_word, frame_);
    n.decode.status_word = kNoWord;
    ++stats_.decodes_done;
    if (g.active.stage != Stage::kComplete) {
      char line[256];
      snprintf(line, sizeof(line),
               "Group %s decoded: %u triangles stored, %u inactive or dropped, %u entries and %u meshes skipped.",
               Hex(g.fingerprint).c_str(), n.decode_counters[2], n.decode_counters[1], n.decode_counters[0],
               n.decode_counters[3]);
      Note(line);
    }
    Enter(n, Stage::kBuild);
  }
}

void Manager::ProcessCut(uint32_t slot, Slot& s, const uint8_t* bytes) {
  const auto it = groups_.find(s.fingerprint);
  if (it == groups_.end()) return;
  Group& g = it->second;
  Generation& n = g.next;
  if (n.serial != s.serial || n.stage != Stage::kCut) return;
  uint32_t counters[5];
  memcpy(counters, bytes + 64, sizeof(counters));
  const Bulk* runs = nullptr;
  for (const Bulk& b : s.bulk)
    if (b.what == Bulk::What::kRuns) runs = &b;
  const uint32_t meshes = g.counts[kC][2];
  if (counters[4] != (0xC0700000u | slot) || runs == nullptr || runs->source_offset != n.runs.offset ||
      runs->readback.bytes < uint64_t{16} * meshes) {
    ++stats_.stale;
    Enter(n, Stage::kCopying);  // record it again
    return;
  }
  memcpy(n.cut_counters, counters, 16);
  n.cut.resize(meshes);
  const uint8_t* r = bulk_bytes_ + runs->readback.offset;
  for (uint32_t m = 0; m < meshes; ++m) {
    uint32_t w[4];
    memcpy(w, r + size_t{m} * 16, 16);
    n.cut[m] = {w[0], w[2], w[3]};
  }
  ++stats_.cuts_done;
  const Generation& a = g.active;
  if (a.stage == Stage::kComplete) {
    // A rebuild: the meshes whose cut changed (a smaller error limit is finer).
    n.changed.assign(meshes, 0);
    uint32_t changed = 0;
    for (uint32_t m = 0; m < meshes; ++m) {
      if (m < a.cut.size() && n.cut[m] == a.cut[m]) continue;
      n.changed[m] = 1;
      ++changed;
      if (m >= a.cut.size()) continue;
      const float now = Float(n.cut[m].limit), before = Float(a.cut[m].limit);
      if (now < before)
        ++stats_.meshes_finer;
      else if (now > before)
        ++stats_.meshes_coarser;
    }
    if (changed == 0) {  // the mips that changed do not change the cut: keep the generation in use
      ++stats_.rebuilds_unchanged;
      FreeGeneration(n);
      return;
    }
  } else {
    char line[256];
    snprintf(line, sizeof(line),
             "Group %s cut: %u meshes, %u meshlets (meshes that did not fit %u, with a bad reference %u, deepest "
             "stack %u).",
             Hex(g.fingerprint).c_str(), meshes, counters[0], counters[1], counters[2], counters[3]);
    Note(line);
  }
  Enter(n, Stage::kSize);
}

void Manager::ProcessBlas(Slot& s) {
  for (const Range& r : s.scratch) scratch_alloc_.FreeNow(r);  // the builds are done
  s.scratch.clear();
  std::vector<uint64_t> touched;
  for (const BlasBuild& b : s.builds) {
    const auto it = groups_.find(b.fingerprint);
    if (it == groups_.end()) continue;
    Generation& n = it->second.next;
    if (n.serial != b.serial || n.stage != Stage::kBuild || b.prefab >= n.prefabs.size() ||
        n.prefabs[b.prefab] != PrefabState::kRecorded)
      continue;
    n.prefabs[b.prefab] = PrefabState::kBuilt;
    --n.unbuilt;
    if (touched.empty() || touched.back() != b.fingerprint) touched.push_back(b.fingerprint);
  }
  for (const uint64_t fp : touched) {
    const auto it = groups_.find(fp);
    if (it == groups_.end()) continue;
    const Generation& n = it->second.next;
    if (n.stage == Stage::kBuild && n.planned && n.unbuilt == 0) Swap(it->second);
  }
}

void Manager::ProcessCheck(uint32_t slot, Slot& s, const uint8_t* bytes) {
  check_recorded_ = false;
  uint32_t w[8 + 64];
  memcpy(w, bytes + 64, sizeof(w));
  if (w[0] != (0xC4EC0000u | slot)) {
    ++stats_.stale;
    return;
  }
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
  c.draw_instances = s.check_draw_instances;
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
           "Check: %u groups, %u instances, %u character and prop instances; %u samples. Where the game shows sky: "
           "%u, ours hit there %u. Where it shows a surface (%u): ours within 1%% %u (%.1f%%), farther %u (%.1f%%), "
           "nearer %u (%.2f%%), no hit %u (%.1f%%); median |difference| %s.",
           c.groups, c.instances, c.draw_instances, c.samples, c.sky_both + c.sky_ours_hit, c.sky_ours_hit, surface, c.within,
           surface ? 100.0 * c.within / surface : 0.0, c.farther, surface ? 100.0 * c.farther / surface : 0.0,
           c.nearer, surface ? 100.0 * c.nearer / surface : 0.0, c.game_hit_ours_missed,
           surface ? 100.0 * c.game_hit_ours_missed / surface : 0.0, median.c_str());
  notes_.push_back(line);  // never dropped
  checks_.push_back(std::move(c));
}

void Manager::ProcessBulk(Slot& s, const survey::SurveyRecord* record) {
  for (const Bulk& b : s.bulk) {
    const auto it = groups_.find(b.fingerprint);
    if (b.what == Bulk::What::kTriangles && it != groups_.end() && record != nullptr) {
      Group& g = it->second;
      Generation& n = g.next;
      // From a record whose size request ran in this list or before it (status 1 or 3).
      for (size_t i = 0; i < s.requests.size(); ++i) {
        if (s.requests[i].first != b.fingerprint ||
            (record->request_status[i] != 1 && record->request_status[i] != 3))
          continue;
        if (n.serial != b.serial || n.stage != Stage::kSize || n.size.mode != 1 ||
            n.size.ticket != s.requests[i].second || n.mesh_triangles.offset != b.source_offset ||
            b.readback.bytes < uint64_t{4} * n.size.mesh_count)
          break;
        n.triangles.assign(n.size.mesh_count, 0);
        memcpy(n.triangles.data(), bulk_bytes_ + b.readback.offset, size_t{n.size.mesh_count} * 4);
        work_words_.Give(n.size.status_word, frame_);
        n.size.status_word = kNoWord;
        ++stats_.sizes_done;
        // A mesh with the same cut must have the same triangles; one that does not is built again (and counted).
        const Generation& a = g.active;
        if (a.stage == Stage::kComplete)
          for (size_t m = 0; m < n.triangles.size() && m < n.changed.size(); ++m)
            if (n.changed[m] == 0 && (m >= a.triangles.size() || a.triangles[m] != n.triangles[m])) {
              n.changed[m] = 1;
              ++stats_.meshes_unexpected;
            }
        Enter(n, Stage::kDecode);
        break;
      }
    } else if (b.what == Bulk::What::kMaskList && it != groups_.end()) {
      if (it->second.mask_round.ticket == b.serial) EndMaskRound(it->second, bulk_bytes_ + b.readback.offset);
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
    // (Runs are read in ProcessCut, the check's image in ProcessCheck.)
    bulk_alloc_.FreeNow(b.readback);  // the copy into it is done
  }
  s.bulk.clear();
}

void Manager::Process(uint32_t slot) {
  Slot& s = slots_[slot];
  const uint8_t* bytes = readback_bytes_ + size_t{slot} * survey::kRecordStride;
  ++stats_.processed;
  survey::SurveyRecord record;
  bool record_ok = false;
  switch (s.purpose) {
    case Purpose::kSurvey:
      if (s.kind != PassKind::kNone) {
        record_ok = survey::Parse(bytes, static_cast<uint32_t>(s.requests.size()), &record) && record.kind == s.kind;
        if (record_ok)
          ProcessSurvey(s, record);
        else
          ++stats_.stale;
      }
      break;
    case Purpose::kCut: ProcessCut(slot, s, bytes); break;
    case Purpose::kBlas: ProcessBlas(s); break;
    case Purpose::kCheck: ProcessCheck(slot, s, bytes); break;
    case Purpose::kScene:
      if (s.table_region != kNoWord) free_table_regions_.push_back(s.table_region);
      break;
    case Purpose::kDraws:
      for (const uint64_t key : s.sections) {  // the lists that took the priors ran before this one
        const auto it = sections_.find(key);
        if (it != sections_.end() && it->second.build_slot == slot && it->second.build_use == s.use &&
            it->second.prior.bytes != 0) {
          blas_alloc_.Free(it->second.prior, frame_);
          it->second.prior = Range{};
        }
      }
      for (const Bulk& b : s.bulk) {
        if (b.what != Bulk::What::kDrawCounters) continue;
        for (uint32_t i = 0; i + 16 <= b.readback.bytes; i += 16) {
          uint32_t c[4];
          memcpy(c, bulk_bytes_ + b.readback.offset + i, 16);
          stats_.draw_inactive += c[2];
          stats_.draw_bones_out += c[3];
          ++stats_.draw_counters_read;
        }
      }
      break;
  }
  ProcessBulk(s, record_ok ? &record : nullptr);
  // Our GPU time in this slot's list.
  const auto q = queues_.find(s.queue);
  const uint64_t frequency = q != queues_.end() ? q->second.frequency : 0;
  for (size_t i = 0; i < s.timing_kinds.size() && frequency != 0; ++i) {
    uint64_t t[2];
    memcpy(t, bytes + kTimingOffset + 16 * i, 16);
    if (t[1] <= t[0] || t[1] - t[0] > frequency) continue;  // not written, or over a second: not ours to count
    if (s.timing_kinds[i] < kTimingKinds) stats_.gpu_ns[s.timing_kinds[i]] += (t[1] - t[0]) * 1000000000ull / frequency;
    ++stats_.gpu_blocks;
  }
}

// Requests waiting less than stuck_frames get every dispatch of their kind; older ones (their group out of view) only
// the surveys of every dispatch.
void Manager::UpdateWants() {
  const bool everything = settings_.survey_every != 0 && frame_ % settings_.survey_every == 0;
  const auto fresh = [&](uint64_t since) { return frame_ - since < settings_.stuck_frames; };
  bool chains[kPassKinds] = {}, decodes = false, close = false;
  for (auto& [fp, g] : groups_) {
    for (int k = 1; k < kB; ++k) chains[k] |= g.copy[k].active && !g.copy[k].done && fresh(g.copy[k].planned);
    const Generation& n = g.next;
    decodes |= ((n.stage == Stage::kSize && n.size.mode == 1) || (n.stage == Stage::kDecode && n.decode.mode == 2)) &&
               fresh(n.since);
    // Work for a base pass list's close: a cut, a prefab read or BLAS builds.
    const bool copied = g.copy[kC].done && g.copy[kL].done && g.copy[kM].done;
    close |= (copied && n.stage == Stage::kCopying) || (g.copy[kC].done && !g.prefabs_requested) ||
             (n.stage == Stage::kBuild && n.planned && n.unrecorded != 0);
  }
  for (int k = 1; k < kB; ++k) wants_[k] = everything || chains[k];
  base_surveys_ = everything || decodes;
  // Masks: rounds due for a group a masked prepass found lately (planned at the close), or the survey of every
  // dispatch (which finds the groups).
  bool rounds_due = false;
  for (auto& [fp, g] : groups_) {
    if (g.mask_round.active || g.masked_frame == 0 || frame_ - g.masked_frame > kMaskSeenFrames) continue;
    const uint64_t wait = g.mask_round_claims != 0 ? kMaskRoundFrames : kMaskIdleFrames;
    rounds_due |= g.mask_round_frame == 0 || frame_ - g.mask_round_frame >= wait;
  }
  masked_surveys_ = everything;
  wants_[Index(PassKind::kMasked)] = everything || rounds_due;
  // Every frame's draws for the scene (else only the frame the check samples), and every frame's base pass close for
  // its environment instances.
  const bool scene = settings_.frame_scene && scene_on_;
  draws_wanted_ = scene || (check_wanted_ && !check_recorded_);
  wants_[kB] = scene || base_surveys_ || close || (check_wanted_ && !check_recorded_);
}

void Manager::AtPresent() {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuPresent]);
  if (readback_bytes_ == nullptr) return;
  // The check sampled lately (RecordSample), once the list it was sampled in is submitted: traced against the scene of
  // its view that a sun's draw built, once that draw's list is submitted to the same queue; when none comes (the scene
  // is off, its View could not be read, a list of a later frame is submitted, so its frame's sun's draw is past, or
  // kCheckOwnScenePresents went by), against a scene of its own. Dropped when its list is not submitted within
  // kCheckWaitFrames.
  if (pending_check_.sampled) {
    const PendingCheck pc = pending_check_;
    uint32_t region = kSceneRegions;
    bool coming = false;  // a scene of its view whose list is not submitted yet
    for (uint32_t r = 0; r < kSceneRegions; ++r) {
      const Scene& sc = scenes_[r];
      if (pc.view_key == 0 || sc.view_key != pc.view_key) continue;
      if (SceneReady(sc, pc.queue))
        region = r;
      else
        coming = true;
    }
    const bool past = pc.view_key == 0 || !(settings_.frame_scene && scene_on_) ||
                      (view_frame_known_ && pc.view_frame != kNoWord &&
                       static_cast<int32_t>(newest_view_frame_ - pc.view_frame) > 0) ||
                      (pc.queue != nullptr && frame_ - pc.submitted_frame >= kCheckOwnScenePresents);
    if (pc.queue != nullptr && (region != kSceneRegions || (past && !coming))) {
      RecordCheckList(pc.queue, region);
    } else if (frame_ - pc.sampled_frame > kCheckWaitFrames) {
      ++stats_.checks_no_scene;
      pending_check_ = PendingCheck{};
      check_recorded_ = false;
    }
  }
  if (draws_wanted_) ++draw_frames_;
  ++frame_;
  most_builds_ = std::max(most_builds_, builds_this_frame_);
  builds_this_frame_ = 0;
  triangles_this_frame_ = 0;
  for (auto& [submitted_to, q] : queues_) {
    if (q.submitted.empty()) continue;
    ++q.value;
    submitted_to->Signal(q.fence, q.value);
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
    ResetLocked(&work);
  }
  for (Allocator* a :
       {&copies_alloc_, &work_alloc_, &soup_alloc_, &blas_alloc_, &scratch_alloc_, &bulk_alloc_, &mask_alloc_,
        &records_alloc_})
    a->Tick(frame_);
  copy_words_.Tick(frame_);
  work_words_.Tick(frame_);
  for (auto it = groups_.begin(); it != groups_.end();) {
    Group& g = it->second;
    if (g.replaced_frame == 0 || frame_ - g.last_frame < kReplacedFrames || frame_ - g.replaced_frame < kReplacedFrames) {
      ++it;
      continue;
    }
    Drop(g);
    it = groups_.erase(it);
  }
  for (auto& [fp, g] : groups_) Advance(g);
  PlanRebuilds();
  DropSections();
  UpdateWants();
}

std::vector<std::string> Manager::Report() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> lines;
  uint32_t complete = 0, building = 0, rebuilding = 0, waiting = 0;
  uint64_t triangles = 0, blas_bytes = 0;
  for (auto& [fp, g] : groups_) {
    const bool in_use = g.active.stage == Stage::kComplete, built = g.next.stage != Stage::kNone;
    complete += in_use;
    building += built;
    rebuilding += in_use && built;
    waiting += in_use && !built && g.mips_hash != g.copied_mips_hash;
    if (in_use)
      for (const uint32_t t : g.active.triangles) triangles += t;
    for (const Range& r : g.active.blas) blas_bytes += r.bytes;
    for (const Range& r : g.next.blas) blas_bytes += r.bytes;
  }
  const Stats& n = stats_;
  const Stats& o = reported_;
  const auto d = [](uint64_t a, uint64_t b) { return static_cast<unsigned long long>(a - b); };
  char line[1400];
  snprintf(line, sizeof(line),
           "Capture: %zu groups (%llu new, %llu dropped), %u in use, %u building (%u of them rebuilds); %.2f M "
           "triangles in use, BLASes %.0f MB; in use: copies %.1f of %u MB, work %.1f of %u MB, soup %.0f of %u MB, "
           "BLAS memory %.0f of %llu MB, status words %u. This window: surveys culling %llu, LOD %llu, meshlet %llu, "
           "base %llu; copy requests %llu, done %llu (sizes differ %llu, out of range %llu, no room %llu, no status "
           "word %llu, arrays changed %llu); cuts %llu of %llu recorded, sizes %llu, decodes %llu, BLAS builds %llu "
           "(%.2f M triangles, most in a frame %u), checks %llu (skipped, depth touched: %llu); records read %llu "
           "(stale %llu, no free slot %llu, never submitted %llu).",
           groups_.size(), d(n.groups_new, o.groups_new), d(n.groups_dropped, o.groups_dropped), complete, building,
           rebuilding, triangles / 1e6, blas_bytes / 1048576.0,
           (copies_bytes_ - kStatusBytes - copies_alloc_.free_bytes()) / 1048576.0, copies_bytes_ >> 20,
           (work_bytes_ - kStatusBytes - work_alloc_.free_bytes()) / 1048576.0, work_bytes_ >> 20,
           (soup_triangles_ - soup_alloc_.free_bytes()) * 36.0 / 1048576.0, (soup_triangles_ * 36u) >> 20,
           (blas_bytes_ - blas_alloc_.free_bytes()) / 1048576.0, static_cast<unsigned long long>(blas_bytes_ >> 20),
           copy_words_.in_use() + work_words_.in_use(), d(n.surveys[kC], o.surveys[kC]),
           d(n.surveys[kL], o.surveys[kL]), d(n.surveys[kM], o.surveys[kM]), d(n.surveys[kB], o.surveys[kB]),
           d(n.requests_sent, o.requests_sent), d(n.copies_done, o.copies_done), d(n.sizes_differ, o.sizes_differ),
           d(n.out_of_range, o.out_of_range), d(n.no_room, o.no_room), d(n.no_status, o.no_status),
           d(n.arrays_changed, o.arrays_changed), d(n.cuts_done, o.cuts_done), d(n.cuts_recorded, o.cuts_recorded),
           d(n.sizes_done, o.sizes_done), d(n.decodes_done, o.decodes_done), d(n.blas_built, o.blas_built),
           (n.blas_triangles - o.blas_triangles) / 1e6, most_builds_, d(n.checks, o.checks),
           d(n.check_skipped_touched, o.check_skipped_touched), d(n.processed, o.processed), d(n.stale, o.stale),
           d(n.no_slot, o.no_slot), d(n.dropped_slots, o.dropped_slots));
  lines.push_back(line);
  // The capture's work runs in many frames: per frame on average. The check's runs once a window: per check.
  // Frames here are presents (with frame generation two per game frame).
  const uint64_t frames = std::max<uint64_t>(frame_ - reported_frame_, 1);
  double cpu_us[kCpuKinds];
  for (int k = 0; k < kCpuKinds; ++k) cpu_us[k] = (n.cpu_ns[k] - o.cpu_ns[k]) / 1e3 / frames;
  const uint64_t checks = d(n.checks, o.checks), own_scenes = d(n.checks_own_scene, o.checks_own_scene);
  double gpu_ms[kTimingKinds], gpu_total = 0;
  for (int k = 0; k < kTimingKinds; ++k) {
    const double ms = (n.gpu_ns[k] - o.gpu_ns[k]) / 1e6;
    gpu_total += ms / frames;
    gpu_ms[k] = k == kCheck ? ms / std::max<uint64_t>(checks, 1)
                : k == kTlas ? ms / std::max<uint64_t>(own_scenes, 1)
                             : ms / frames;
  }
  snprintf(line, sizeof(line),
           "GPU time of our work: %.3f ms a present (surveys at the culling chains %.3f, base pass surveys and decodes "
           "%.3f, cuts %.3f, BLAS builds %.3f, characters and props %.3f, scenes at the sun's draw %.3f, the sun's "
           "pass %.3f); per check (%llu this window): depth sample and rays %.3f ms against %u instances, a scene of "
           "its own %.3f ms (%llu checks built one); %llu blocks timed. CPU under the capture's lock, us a present: "
           "list closes %.1f (characters' and props' sections %.1f), sun draws %.1f, submissions %.1f, presents %.1f.",
           gpu_total, gpu_ms[kChainSurveys], gpu_ms[kBaseSurveys], gpu_ms[kCuts], gpu_ms[kBlasBuilds], gpu_ms[kDraws],
           gpu_ms[kScene], gpu_ms[kSunPass], checks, gpu_ms[kCheck], last_check_instances_, gpu_ms[kTlas],
           static_cast<unsigned long long>(own_scenes), d(n.gpu_blocks, o.gpu_blocks), cpu_us[kCpuClose],
           cpu_us[kCpuDraws], cpu_us[kCpuSun], cpu_us[kCpuSubmit], cpu_us[kCpuPresent]);
  lines.push_back(line);
  snprintf(line, sizeof(line),
           "Streaming this window: first builds %llu; rebuilds started %llu, done %llu, nothing to rebuild %llu; "
           "meshes cut finer %llu, coarser %llu (triangle counts changed with the same cut: %llu); prefabs rebuilt "
           "%llu, kept %llu. Now %u groups with changed mips wait for a rebuild. Characters and props: %llu "
           "sections drawn, %.2f M triangles (no room %llu; triangles out of range %llu, bone rows out of range %llu); "
           "masked %llu (masks copied %llu, left opaque for want of room %llu).",
           d(n.first_builds, o.first_builds), d(n.rebuilds, o.rebuilds), d(n.rebuilds_done, o.rebuilds_done),
           d(n.rebuilds_unchanged, o.rebuilds_unchanged), d(n.meshes_finer, o.meshes_finer),
           d(n.meshes_coarser, o.meshes_coarser), d(n.meshes_unexpected, o.meshes_unexpected),
           d(n.prefabs_rebuilt, o.prefabs_rebuilt), d(n.prefabs_reused, o.prefabs_reused), waiting,
           d(n.draws, o.draws), (n.draw_triangles - o.draw_triangles) / 1e6, d(n.draws_no_room, o.draws_no_room),
           d(n.draw_inactive, o.draw_inactive), d(n.draw_bones_out, o.draw_bones_out), d(n.draws_masked, o.draws_masked),
           d(n.draw_masks_copied, o.draw_masks_copied), d(n.draw_masks_no_room, o.draw_masks_no_room));
  lines.push_back(line);
  {
    uint64_t section_triangles = 0, section_blas = 0;
    for (const auto& [key, sec] : sections_) {
      section_triangles += sec.triangles;
      section_blas += sec.blas.bytes;
    }
    const Scene& last = scenes_[(scene_next_ + kSceneRegions - 1) % kSceneRegions];
    snprintf(line, sizeof(line),
             "Characters and props kept: sections built %llu, refit %llu, kept %llu, waiting for the build budget %llu, "
             "waiting for an unsubmitted list that builds them %llu (with the BLAS before %llu), dropped %llu; %zu kept "
             "now (%.2f M triangles, "
             "BLASes %.0f MB); draws of another view than their list's %llu. Scenes: environment instances written "
             "%llu, TLASes built %llu (the last: %u environment and %u character and prop instances); with no base "
             "pass $Globals yet %llu, no free table region %llu; character and prop lists submitted after their view's "
             "scene %llu. Checks against the sun's scene %llu, against their own %llu, dropped %llu.",
             d(n.sections_built, o.sections_built), d(n.sections_refit, o.sections_refit),
             d(n.sections_kept, o.sections_kept), d(n.sections_waiting, o.sections_waiting),
             d(n.sections_pending, o.sections_pending), d(n.sections_prior, o.sections_prior),
             d(n.sections_dropped, o.sections_dropped), sections_.size(),
             section_triangles / 1e6, section_blas / 1048576.0, d(n.draws_other_view, o.draws_other_view),
             d(n.scene_environments, o.scene_environments), d(n.scene_tlases, o.scene_tlases), last.environment,
             last.draws, d(n.scene_no_globals, o.scene_no_globals), d(n.scene_no_tables, o.scene_no_tables),
             d(n.late_draw_lists, o.late_draw_lists), d(n.checks_sun_scene, o.checks_sun_scene),
             d(n.checks_own_scene, o.checks_own_scene), d(n.checks_no_scene, o.checks_no_scene));
    lines.push_back(line);
  }
  uint32_t masked_groups = 0;
  for (const auto& [fp, g] : groups_) masked_groups += g.masked_frame != 0 && frame_ - g.masked_frame <= kMaskSeenFrames;
  snprintf(line, sizeof(line),
           "Masks this window: masked prepass surveys %llu, groups it found lately %u; rounds %llu (%llu claimed "
           "materials), materials captured: masked %llu, opaque %llu, transparent %llu, not planned for want of room %llu; pool slots in "
           "use %u of %u.",
           d(n.surveys[Index(PassKind::kMasked)], o.surveys[Index(PassKind::kMasked)]), masked_groups,
           d(n.mask_rounds, o.mask_rounds), d(n.mask_rounds_claimed, o.mask_rounds_claimed),
           d(n.masks_masked, o.masks_masked), d(n.masks_opaque, o.masks_opaque),
           d(n.masks_transparent, o.masks_transparent), d(n.masks_no_room, o.masks_no_room),
           static_cast<unsigned>(mask_alloc_.in_use() / 256), std::min<uint32_t>(settings_.mask_slots, 4096));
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
  if (notes_dropped_ != 0) lines.push_back("(" + std::to_string(notes_dropped_) + " more group notes this window.)");
  notes_dropped_ = 0;
  most_builds_ = 0;
  late_notes_ = 0;
  reported_ = stats_;
  reported_frame_ = frame_;
  return lines;
}

std::vector<CheckResult> Manager::TakeChecks() {
  std::lock_guard lock(mutex_);
  std::vector<CheckResult> taken;
  taken.swap(checks_);
  return taken;
}

Manager::Stats Manager::stats() {
  std::lock_guard lock(mutex_);
  return stats_;
}

bool Manager::CutOf(uint64_t fingerprint, CutView* view) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.active.stage != Stage::kComplete) return false;
  const Group& g = it->second;
  view->mesh_count = g.counts[kC][2];
  view->runs = g.active.runs.offset;
  view->entries = g.active.entries.offset;
  view->capacity = g.active.entries.bytes / 8;
  memcpy(view->counters, g.active.cut_counters, sizeof(view->counters));
  return true;
}

bool Manager::SoupOf(uint64_t fingerprint, uint32_t* first, std::vector<uint32_t>* mesh_triangles) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.active.stage != Stage::kComplete) return false;
  *first = it->second.active.soup.offset;
  *mesh_triangles = it->second.active.triangles;
  return true;
}

bool Manager::GroupOf(uint64_t fingerprint, GroupView* view) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end()) return false;
  const Group& g = it->second;
  view->serial = g.active.stage == Stage::kComplete ? g.active.serial : 0;
  view->building = g.next.stage != Stage::kNone ? g.next.serial : 0;
  view->prefabs = g.prefabs;
  view->blas = g.active.blas_addresses;
  return true;
}

bool Manager::CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  const int k = Index(kind);
  if (it == groups_.end() || array > 4) return false;
  const Group& g = it->second;
  if (!g.copy[k].done) return false;  // none yet, or a newer one on its way
  *offset = g.copies[k][array].offset;
  *bytes = static_cast<uint32_t>(uint64_t{g.counts[k][array]} * survey::DwordsPerElement(kind, array) * 4);
  return true;
}

bool Manager::MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.mask_table.bytes == 0) return false;
  *table = it->second.mask_table.offset;
  *slots = it->second.mask_slots;
  return true;
}

bool Manager::Ready(uint64_t fingerprint) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  return it != groups_.end() && it->second.active.stage == Stage::kComplete;
}

size_t Manager::group_count() {
  std::lock_guard lock(mutex_);
  return groups_.size();
}

uint32_t Manager::status_words_in_use() {
  std::lock_guard lock(mutex_);
  return copy_words_.in_use() + work_words_.in_use();
}

void Manager::InUse(uint64_t bytes[5]) {
  std::lock_guard lock(mutex_);
  bytes[0] = copies_alloc_.in_use();
  bytes[1] = work_alloc_.in_use();
  bytes[2] = soup_alloc_.in_use();
  bytes[3] = blas_alloc_.in_use();
  bytes[4] = scratch_alloc_.in_use();
}

}  // namespace ff7rt::capture
