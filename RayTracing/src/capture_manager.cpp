// The capture manager's bookkeeping (capture_manager.hpp): its buffers and allocators, the record slots and their
// readbacks, a list's close, submission and reset, the present (fences, readbacks, the plans for the next frame) and
// the log. The environment's capture is in capture_environment.cpp, the characters and props in capture_draws.cpp,
// the scenes and the depth check in capture_scene.cpp.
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
#include "capture_internal.hpp"
#include "compute.hpp"
#include "gpu_crash.hpp"
#include "group_instances.h"
#include "kDepthCheck.h"
#include "kDepthCheckClear.h"
#include "kDepthCheckSample.h"
#include "kEnvironmentCount.h"
#include "kEnvironmentDecide.h"
#include "kEnvironmentPlace.h"
#include "kEnvironmentRest.h"
#include "kEnvironmentWindPlace.h"
#include "kMeshRecords.h"
#include "kSceneGather.h"
#include "kSectionFinalize.h"
#include "kSectionReset.h"
#include "lamp_pattern.h"
#include "scene_places.h"
#include "wind_pose.hpp"
#include "wind_probe.hpp"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Allocator and status words

bool Manager::Impl::Retirement::CanReuse(uint64_t taken, uint64_t freed) const {
  if (frame - freed < kQuarantineFrames) return false;
  const auto it = std::lower_bound(pending.begin(), pending.end(), taken);
  return it == pending.end() || *it > freed;
}

bool Manager::Impl::Allocator::Allocate(uint32_t bytes, Range* range) {
  const uint32_t aligned = (bytes + 255) & ~255u;
  if (aligned < bytes) return false;
  if (aligned == 0) {
    *range = Range{0, 0};
    return true;
  }
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    if (it->bytes < aligned) continue;
    *range = Range{it->offset, aligned, frame_};
    it->offset += aligned;
    it->bytes -= aligned;
    if (it->bytes == 0) free_.erase(it);
    return true;
  }
  return false;
}

bool Manager::Impl::Allocator::AllocateSlots(uint32_t limit, Range* range) {
  if (limit == 0 || limit > UINT32_MAX / 256) return false;
  if (Allocate(limit * 256, range)) return true;
  // A few live cutouts in every block of 64 can prevent a full allocation
  // while the majority of the slots are free. Do not strand those slots.
  const uint32_t largest = longest_free();
  return largest != 0 && Allocate(largest, range);
}

uint32_t Manager::Impl::Allocator::longest_free() const {
  uint32_t longest = 0;
  for (const Range& r : free_) longest = std::max(longest, r.bytes);
  return longest;
}

// A range goes back whole: allocations are 256-byte multiples (a range read back keeps its exact size).
void Manager::Impl::Allocator::Insert(const Range& given) {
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

void Manager::Impl::Allocator::Free(const Range& range, uint64_t frame) {
  if (range.bytes != 0) quarantine_.push_back({frame, range});
}

void Manager::Impl::Allocator::FreeNow(const Range& range) {
  if (range.bytes != 0) Insert(range);
}

void Manager::Impl::Allocator::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, range] = quarantine_[i];
    if (retirement.CanReuse(range.taken, freed)) Insert(range);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

bool Manager::Impl::MemoryShort() const {
  if (short_of_room_) return true;
  for (const Allocator* a :
       {&copies_alloc_, &work_alloc_, &soup_alloc_, &blas_alloc_, &records_alloc_, &mask_alloc_, &albedo_alloc_})
    if (a->total() != 0 && a->free_bytes() * 100 < a->total() * settings_.keep_free_percent) return true;
  return false;
}

void Manager::Impl::DropReplaced() {
  uint64_t oldest = 0;  // the kept group unseen the longest
  uint64_t oldest_frame = ~uint64_t{0};
  kept_groups_ = 0;
  for (auto it = groups_.begin(); it != groups_.end();) {
    Group& g = it->second;
    if (g.replaced_frame == 0 || frame_ - g.last_frame < kReplacedFrames ||
        frame_ - g.replaced_frame < kReplacedFrames) {
      ++it;
      continue;
    }
    if (g.active.stage == Stage::kComplete) {
      if (frame_ - g.last_frame < settings_.keep_unseen_frames) {
        ++kept_groups_;
        if (g.last_frame < oldest_frame) {
          oldest_frame = g.last_frame;
          oldest = it->first;
        }
        ++it;
        continue;
      }
      stats_.kept_dropped_age += settings_.keep_unseen_frames != 0;
    }
    Drop(g);
    it = groups_.erase(it);
  }
  if (kept_groups_ != 0 && MemoryShort()) {
    const auto it = groups_.find(oldest);
    Drop(it->second);
    groups_.erase(it);
    --kept_groups_;
    ++stats_.kept_dropped_room;
  }
  short_of_room_ = false;
}

uint64_t Manager::Impl::Allocator::free_bytes() const {
  uint64_t n = 0;
  for (const Range& r : free_) n += r.bytes;
  return n;
}

bool Manager::Impl::StatusWords::Take(uint32_t* offset) {
  uint32_t word;
  if (!free_.empty()) {
    word = free_.back();
    free_.pop_back();
  } else if (next_ < capacity_) {
    word = next_++;
  } else {
    return false;
  }
  taken_[word] = frame_;
  ++in_use_;
  *offset = word * 4;
  return true;
}

void Manager::Impl::StatusWords::Give(uint32_t offset, uint64_t frame) {
  if (offset == kNoWord) return;
  quarantine_.push_back({frame, offset / 4});
  --in_use_;
}

void Manager::Impl::StatusWords::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, word] = quarantine_[i];
    if (retirement.CanReuse(taken_[word], freed)) free_.push_back(word);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

// ---------------------------------------------------------------------------------------------------------------
// Setup

bool Manager::Impl::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  device_ = device;
  settings_ = settings;
  settings_.max_rebuilding = std::max<uint32_t>(settings_.max_rebuilding, 1);
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5_)))) {
    *error = "no ID3D12Device5 (ray tracing)";
    return false;
  }
  if (!survey::Initialize(device, error, settings.owned_uv, settings.wind_map) || !capture::Initialize(device, error) ||
      !draws::Initialize(device, error))
    return false;
  if ((settings.wind_probe || settings.wind_cache) &&
      !wind_probe::Initialize(device, &wind_root_, &wind_pso_, error, settings.wind_cache ? &wind_publish_ : nullptr))
    return false;
  const auto mb = [](uint32_t m) { return static_cast<uint32_t>(std::min<uint64_t>(uint64_t{m} << 20, 4095u << 20)); };
  copies_bytes_ = mb(settings.copies_mb);
  work_bytes_ = mb(settings.work_mb);
  const uint32_t soup_bytes = mb(settings.soup_mb);
  soup_triangles_ = soup_bytes / 36;
  blas_bytes_ = mb(settings.blas_mb);
  scratch_bytes_ = mb(settings.scratch_mb);
  const auto uav = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  copies_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, copies_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  work_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, work_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  soup_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, soup_bytes, uav, D3D12_RESOURCE_STATE_COMMON);
  soup_uv_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{soup_triangles_} * 12, uav,
                                 D3D12_RESOURCE_STATE_COMMON);
  masks_ = compute::MakeBuffer(
      device, D3D12_HEAP_TYPE_DEFAULT,
      uint64_t{settings.mask_slots} * survey::kMaskSlotBytes + uint64_t{FF7RT_PATTERN_SLOTS} * FF7RT_PATTERN_BYTES, uav,
      D3D12_RESOURCE_STATE_COMMON);
  records_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kRecords} * 8, uav, D3D12_RESOURCE_STATE_COMMON);
  records_alloc_.Reset(0, kRecords * 8);
  mask_slots_ = settings.mask_slots;
  mask_alloc_.Reset(0, std::min<uint32_t>(settings.mask_slots, 4096) * 256);
  albedo_tiles_ = std::max<uint32_t>(settings.albedo_tiles, survey::kAlbedoClaims);
  albedo_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{albedo_tiles_} * survey::kAlbedoTileBytes,
                                uav, D3D12_RESOURCE_STATE_COMMON);
  albedo_records_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kRecords} * 4, uav, D3D12_RESOURCE_STATE_COMMON);
  albedo_alloc_.Reset(0, albedo_tiles_ * 256);
  section_slots_ = std::clamp<uint32_t>(settings.albedo_sections, 64, 1u << 16);
  section_albedo_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{section_slots_} * survey::kSectionBytes, uav,
                          D3D12_RESOURCE_STATE_COMMON);
  section_alloc_.Reset(0, section_slots_ * 256);
  section_resets_.clear();
  section_samplings_ = 0;
  blas_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, blas_bytes_, uav,
                              D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  scratch_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scratch_bytes_, uav, D3D12_RESOURCE_STATE_COMMON);
  survey_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSlots} * survey::kRecordStride + kStatusBytes, uav,
                          D3D12_RESOURCE_STATE_COMMON);
  readback_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, uint64_t{kSlots} * survey::kRecordStride,
                                  D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
  bulk_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_READBACK, kBulkBytes, D3D12_RESOURCE_FLAG_NONE,
                              D3D12_RESOURCE_STATE_COPY_DEST);
  upload_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD,
                                uint64_t{kMeshTables} + uint64_t{kMeshViews} * kMeshTableBytes,
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  draw_instances_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kDrawRing} * 64, uav, D3D12_RESOURCE_STATE_COMMON);
  stage_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, kStageBytes, uav, D3D12_RESOURCE_STATE_COMMON);
  places_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, FF7RT_PLACES_BYTES, uav, D3D12_RESOURCE_STATE_COMMON);
  batch_upload_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, kBatchUploadBytes, D3D12_RESOURCE_FLAG_NONE,
                                      D3D12_RESOURCE_STATE_GENERIC_READ);
  ring_info_.assign(kDrawRing, RingInfo{});
  if (copies_ == nullptr || work_ == nullptr || soup_ == nullptr || soup_uv_ == nullptr || masks_ == nullptr ||
      albedo_ == nullptr || albedo_records_ == nullptr || section_albedo_ == nullptr || records_ == nullptr ||
      blas_ == nullptr || scratch_ == nullptr || survey_ == nullptr || readback_ == nullptr || bulk_ == nullptr ||
      upload_ == nullptr || draw_instances_ == nullptr || stage_ == nullptr || places_ == nullptr ||
      batch_upload_ == nullptr) {
    *error = "the capture's buffers could not be created";
    return false;
  }
  if (FAILED(readback_->Map(0, nullptr, reinterpret_cast<void**>(&readback_bytes_))) ||
      FAILED(bulk_->Map(0, nullptr, reinterpret_cast<void**>(&bulk_bytes_))) ||
      FAILED(upload_->Map(0, nullptr, reinterpret_cast<void**>(&upload_bytes_))) ||
      FAILED(batch_upload_->Map(0, nullptr, reinterpret_cast<void**>(&batch_upload_bytes_)))) {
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
  scene_capacity_ = settings.max_instances + kMaxDrawInstances + FF7RT_MESH_INSTANCES;
  scene_instances_ =
      compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSceneRegions} * scene_capacity_ * 64, uav,
                          D3D12_RESOURCE_STATE_COMMON);
  scene_tables_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_UPLOAD, uint64_t{kSceneTableRegions} * kTableHalf,
                                      D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
  scene_blocks_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, uint64_t{kSceneRegions} * kSceneBlockBytes, uav,
                                      D3D12_RESOURCE_STATE_COMMON);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO scene_info = {};
  if (scene_instances_ != nullptr) {
    const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS scene_inputs =
        accel::TlasInputs(scene_instances_->GetGPUVirtualAddress(), scene_capacity_);
    device5_->GetRaytracingAccelerationStructurePrebuildInfo(&scene_inputs, &scene_info);
  }
  for (ID3D12Resource*& t : scene_tlas_)
    t = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scene_info.ResultDataMaxSizeInBytes, uav,
                            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
  scene_tlas_scratch_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, scene_info.ScratchDataSizeInBytes, uav,
                                            D3D12_RESOURCE_STATE_COMMON);
  bool tlases = true;
  for (ID3D12Resource* t : scene_tlas_) tlases = tlases && t != nullptr;
  if (scene_instances_ == nullptr || scene_tables_ == nullptr || scene_blocks_ == nullptr || !tlases ||
      scene_tlas_scratch_ == nullptr ||
      FAILED(scene_tables_->Map(0, nullptr, reinterpret_cast<void**>(&scene_tables_bytes_)))) {
    *error = "the scene's buffers could not be created";
    return false;
  }
  for (const NamedBuffer& b : NamedBuffers()) b.resource->SetName(b.name);  // build 3 (8): for GPU crash reports
  free_table_regions_.clear();
  for (uint32_t r = kSceneTableRegions; r-- > 0;) free_table_regions_.push_back(r);
  const D3D12_QUERY_HEAP_DESC query_desc = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2 * kQueryPairs, 0};
  if (FAILED(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&timestamps_)))) timestamps_ = nullptr;  // no timing
  // A scene's environment (group_instances.hlsl) and the check (depth_check.hlsl).
  const auto srv_static = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const auto volatile_data = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  environment_root_ = compute::MakeRootSignature(device,
                                                 {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
                                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data),
                                                  compute::RootConstants(2, 0, settings.wind_pose ? 9 : 7)},
                                                 "environment", error);
  records_root_ =
      compute::MakeRootSignature(device,
                                 {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, volatile_data),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
                                  compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
                                  compute::RootConstants(0, 0, kRecordsSoupMap + sizeof(survey::SoupMap) / 4)},
                                 "records", error);
  D3D12_DESCRIPTOR_RANGE1 depth_range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
      1,
      0,
      0,
      D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
      0};
  const D3D12_ROOT_PARAMETER1 depth_table = compute::RootTable(&depth_range);
  check_root_ = compute::MakeRootSignature(
      device,
      {depth_table, compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data), compute::RootConstants(0, 99, 15),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5, 0, volatile_data)},
      "check", error);
  // The scene's characters and props (scene_gather.hlsl): its block table (written at its list's submission), the
  // draw ring, the scenes' instances; the first slot, the slots and the copies' counter (build 51) in the work buffer.
  gather_root_ = compute::MakeRootSignature(
      device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data), compute::RootConstants(0, 0, 3),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data)},
      "gather", error);
  gather_pso_ = compute::MakePipeline(device, gather_root_, kSceneGather, sizeof(kSceneGather), "gather", error);
  // The sections' albedo (section_albedo.hlsl): the slots to clear, the slots, the constants.
  section_root_ = compute::MakeRootSignature(
      device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 9, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data), compute::RootConstants(0, 99, 6)},
      "section albedo", error);
  section_reset_pso_ = section_root_ == nullptr ? nullptr
                                                : compute::MakePipeline(device, section_root_, kSectionReset,
                                                                        sizeof(kSectionReset), "section reset", error);
  section_finalize_pso_ = section_root_ == nullptr
                              ? nullptr
                              : compute::MakePipeline(device, section_root_, kSectionFinalize, sizeof(kSectionFinalize),
                                                      "section finalize", error);
  environment_count_ = compute::MakePipeline(device, environment_root_, kEnvironmentCount, sizeof(kEnvironmentCount),
                                             "environment count", error);
  environment_decide_ = compute::MakePipeline(device, environment_root_, kEnvironmentDecide, sizeof(kEnvironmentDecide),
                                              "environment decide", error);
  environment_place_ = compute::MakePipeline(
      device, environment_root_, settings.wind_pose ? kEnvironmentWindPlace : kEnvironmentPlace,
      settings.wind_pose ? sizeof(kEnvironmentWindPlace) : sizeof(kEnvironmentPlace), "environment place", error);
  environment_rest_ = compute::MakePipeline(device, environment_root_, kEnvironmentRest, sizeof(kEnvironmentRest),
                                            "environment rest", error);
  records_pso_ = records_root_ == nullptr ? nullptr
                                          : compute::MakePipeline(device, records_root_, kMeshRecords,
                                                                  sizeof(kMeshRecords), "records", error);
  check_clear_ =
      compute::MakePipeline(device, check_root_, kDepthCheckClear, sizeof(kDepthCheckClear), "check clear", error);
  check_pso_ = compute::MakePipeline(device, check_root_, kDepthCheck, sizeof(kDepthCheck), "check", error);
  check_sample_ =
      compute::MakePipeline(device, check_root_, kDepthCheckSample, sizeof(kDepthCheckSample), "check sample", error);
  if (environment_count_ == nullptr || environment_decide_ == nullptr || environment_place_ == nullptr ||
      environment_rest_ == nullptr || check_clear_ == nullptr || check_pso_ == nullptr || check_sample_ == nullptr ||
      gather_pso_ == nullptr || section_reset_pso_ == nullptr || section_finalize_pso_ == nullptr)
    return false;
  // Our own command lists at the present: the check's, and the batches of kept draws no scene took.
  if (!CreateOwnList(&check_own_, error) || !CreateOwnList(&batch_own_, error)) return false;
  check_own_.list->SetName(L"FF7RT check list");  // build 3 (8): for GPU crash reports
  batch_own_.list->SetName(L"FF7RT batch list");
  copies_alloc_.Reset(kStatusBytes, copies_bytes_ - kStatusBytes);
  work_alloc_.Reset(kWorkStart, work_bytes_ - kWorkStart);
  if (settings.wind_cache && !work_alloc_.Allocate(wind_probe::kCacheBytes, &wind_cache_)) {
    *error = "no workspace for the palm animation";
    return false;
  }
  ResetMeshlets();
  soup_alloc_.Reset(0, soup_triangles_);
  if (settings.break_soup != 0) {
    std::vector<Range> pieces;
    for (Range piece, between; soup_alloc_.Allocate(settings.break_soup, &piece);) {
      pieces.push_back(piece);
      if (!soup_alloc_.Allocate(1, &between)) break;  // (never given back: it keeps the pieces apart)
    }
    for (const Range& r : pieces) soup_alloc_.FreeNow(r);
  }
  blas_alloc_.Reset(0, static_cast<uint32_t>(blas_bytes_));
  const uint32_t batches = accel::ScratchTurns::Room(scratch_bytes_);  // the pool's front: the batches' (RecordDraws)
  scratch_alloc_.Reset(batches, static_cast<uint32_t>(scratch_bytes_ - batches));
  if (settings.wind_pose) {
    if (!wind_pose::Initialize(device, &pose_root_, &pose_pso_, error)) return false;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> parts;
    const auto inputs = wind_pose::Inputs(soup_->GetGPUVirtualAddress(), &parts, settings.wind_refit);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device5_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    const UINT count = settings.wind_shared ? wind_pose::kShared : 1;
    const UINT64 scratch = std::max(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes);
    const UINT64 stride = (info.ResultDataMaxSizeInBytes + 255) & ~UINT64{255};
    for (auto& p : palm_) {
      if (!info.ResultDataMaxSizeInBytes || !info.ScratchDataSizeInBytes || !stride || stride > blas_bytes_ / count ||
          scratch > scratch_bytes_ || !work_alloc_.Allocate(16 * wind_pose::kPoints, &p.placements) ||
          !soup_alloc_.Allocate(count * wind_pose::kTriangles, &p.soup) ||
          !records_alloc_.Allocate(count * 16, &p.records) ||
          !blas_alloc_.Allocate(static_cast<uint32_t>(stride * count), &p.blas) ||
          !scratch_alloc_.Allocate(static_cast<uint32_t>(scratch), &p.scratch)) {
        *error = "no room for the diagnostic palm geometry";
        return false;
      }
      p.stride = settings.wind_shared ? static_cast<uint32_t>(stride) : 0;
    }
  }
  bulk_alloc_.Reset(0, kBulkBytes);
  copy_words_.Reset(kStatusBytes / 4);
  work_words_.Reset(kStatusBytes / 4);
  slots_.assign(kSlots, Slot{});
  decode_batches_.Clear();
  watch_count_ = 0;
  for (auto& w : wants_) w = true;  // survey everything in the first frame
  wants_[0] = false;
  return true;
}

void Manager::Impl::Shutdown() {
  std::lock_guard lock(mutex_);
  compute::Release(wind_pso_);
  compute::Release(wind_publish_);
  wind_publish_ = nullptr;
  wind_cache_ = {};
  wind_cached_ = false;
  compute::Release(pose_pso_);
  compute::Release(pose_root_);
  pose_pso_ = nullptr;
  pose_root_ = nullptr;
  pose_report_ = 0;
  compute::Release(wind_root_);
  wind_pso_ = nullptr;
  wind_root_ = nullptr;
  for (auto& [queue, q] : queues_) compute::Release(q.fence);
  queues_.clear();
  for (IUnknown* p : {static_cast<IUnknown*>(copies_),
                      static_cast<IUnknown*>(work_),
                      static_cast<IUnknown*>(soup_),
                      static_cast<IUnknown*>(soup_uv_),
                      static_cast<IUnknown*>(masks_),
                      static_cast<IUnknown*>(albedo_),
                      static_cast<IUnknown*>(albedo_records_),
                      static_cast<IUnknown*>(section_albedo_),
                      static_cast<IUnknown*>(section_root_),
                      static_cast<IUnknown*>(section_reset_pso_),
                      static_cast<IUnknown*>(section_finalize_pso_),
                      static_cast<IUnknown*>(records_),
                      static_cast<IUnknown*>(records_pso_),
                      static_cast<IUnknown*>(records_root_),
                      static_cast<IUnknown*>(blas_),
                      static_cast<IUnknown*>(scratch_),
                      static_cast<IUnknown*>(survey_),
                      static_cast<IUnknown*>(readback_),
                      static_cast<IUnknown*>(bulk_),
                      static_cast<IUnknown*>(upload_),
                      static_cast<IUnknown*>(heap_),
                      static_cast<IUnknown*>(environment_count_),
                      static_cast<IUnknown*>(environment_decide_),
                      static_cast<IUnknown*>(environment_place_),
                      static_cast<IUnknown*>(environment_rest_),
                      static_cast<IUnknown*>(environment_root_),
                      static_cast<IUnknown*>(gather_pso_),
                      static_cast<IUnknown*>(gather_root_),
                      static_cast<IUnknown*>(check_pso_),
                      static_cast<IUnknown*>(check_clear_),
                      static_cast<IUnknown*>(check_root_),
                      static_cast<IUnknown*>(timestamps_),
                      static_cast<IUnknown*>(check_sample_),
                      static_cast<IUnknown*>(check_frame_),
                      static_cast<IUnknown*>(draw_instances_),
                      static_cast<IUnknown*>(stage_),
                      static_cast<IUnknown*>(places_),
                      static_cast<IUnknown*>(batch_upload_),
                      static_cast<IUnknown*>(scene_instances_),
                      static_cast<IUnknown*>(scene_tables_),
                      static_cast<IUnknown*>(scene_tlas_scratch_),
                      static_cast<IUnknown*>(scene_blocks_),
                      static_cast<IUnknown*>(device5_)})
    compute::Release(p);
  for (ID3D12Resource*& t : scene_tlas_) {
    compute::Release(t);
    t = nullptr;
  }
  scene_instances_ = scene_tables_ = scene_tlas_scratch_ = scene_blocks_ = nullptr;
  scene_tables_bytes_ = nullptr;
  for (Scene& sc : scenes_) sc = Scene{};
  for (PalmRegion& p : palm_) p = PalmRegion{};
  scene_next_ = 0;
  free_table_regions_.clear();
  mesh_addresses_.clear();
  mesh_entries_.clear();
  for (auto& v : mesh_views_) v = {};
  check_region_ = kNoWord;
  pending_check_ = PendingCheck{};
  env_globals_ = 0;
  env_origin_read_ = false;
  env_base_frame_ = kNoFrame;
  light_batch_frame_ = environment_first_ = environment_built_ = kNoFrame;
  env_drawn_ = true;
  draw_blocks_.clear();
  kept_.clear();
  kept_lists_.clear();
  kept_spare_ = {};
  stage_seen_.Clear();
  draw_items_ = {};
  batch_order_ = {};
  batch_records_ = {};
  batch_serials_ = {};
  batch_groups_ = {};
  scene_items_ = {};
  for (Layout& l : layouts_) l = Layout{};
  for (EnvironmentRead& r : environment_reads_) r = EnvironmentRead{};
  environment_read_ = environment_step_ = 0;
  shot_ = 1;
  shot_frame_ = kNoWord;
  scene_serial_ = 0;
  last_unfit_ = watch_from_ = watch_until_ = 0;
  last_fit_record_ = ~0ull;
  for (uint64_t& f : surveyed_) f = 0;
  surveyed_next_ = 0;
  newest_view_frame_ = 0;
  view_frame_known_ = false;
  draw_ring_next_ = 0;
  stage_next_ = 0;
  stage_lap_ = 0;
  batch_upload_next_ = 0;
  batch_upload_lap_ = 0;
  ring_info_.clear();
  pass_times_.Clear();
  last_spike_check_ = 0;
  next_submit_order_ = 0;
  ready_slots_.clear();
  bone_rows_.clear();
  sections_.clear();
  characters_.clear();
  presents_since_sweep_ = 0;
  draw_frames_ = 1;
  occurrence_views_.clear();
  draw_masks_.clear();
  bodies_.clear();
  one_sided_.clear();
  staged_uvs_.clear();
  copies_ = work_ = soup_ = soup_uv_ = masks_ = albedo_ = albedo_records_ = section_albedo_ = records_ = blas_ =
      scratch_ = survey_ = readback_ = bulk_ = upload_ = nullptr;
  records_pso_ = nullptr;
  records_root_ = nullptr;
  heap_ = nullptr;
  environment_count_ = environment_decide_ = environment_place_ = environment_rest_ = nullptr;
  check_pso_ = check_clear_ = gather_pso_ = nullptr;
  environment_root_ = check_root_ = gather_root_ = nullptr;
  timestamps_ = nullptr;
  check_sample_ = nullptr;
  check_frame_ = nullptr;
  draw_instances_ = nullptr;
  stage_ = places_ = nullptr;
  places_frame_ = kNoFrame;
  batch_upload_ = nullptr;
  batch_upload_bytes_ = nullptr;
  draws::Shutdown();
  ReleaseOwnList(&check_own_);
  ReleaseOwnList(&batch_own_);
  device5_ = nullptr;
  readback_bytes_ = bulk_bytes_ = upload_bytes_ = nullptr;
  groups_.clear();
  globals_.clear();
}

// ---------------------------------------------------------------------------------------------------------------
// Record slots, timings, notes

uint32_t Manager::Impl::AllocateSlot(Purpose purpose) {
  for (uint32_t i = 0; i < kSlots; ++i) {
    const uint32_t slot = (next_slot_ + i) % kSlots;
    if (slots_[slot].state != SlotState::kFree) continue;
    next_slot_ = (slot + 1) % kSlots;
    slots_[slot].Reset();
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

void Manager::Impl::Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state,
                        ListWork::State wanted) {
  if (*state == wanted) return;
  if (*state != ListWork::State::kCommon) compute::Transition(list, resource, Native(*state), Native(wanted));
  *state = wanted;  // from COMMON: promoted at its first use in this list
}

uint32_t Manager::Impl::Ticket() {
  const uint32_t ticket = next_ticket_++;
  if (next_ticket_ == 0) next_ticket_ = 1;  // a status word that was never used holds 0
  return ticket;
}

uint32_t Manager::Impl::BeginTiming(ID3D12GraphicsCommandList* list) {
  if (timestamps_ == nullptr) return kNoWord;
  const uint32_t query = 2 * next_query_;
  next_query_ = (next_query_ + 1) % kQueryPairs;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query);
  return query;
}

void Manager::Impl::EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind) {
  if (query == kNoWord) return;
  list->EndQuery(timestamps_, D3D12_QUERY_TYPE_TIMESTAMP, query + 1);
  work->timings.push_back({query, kind});
}

void Manager::Impl::Note(const std::string& line) {
  if (notes_.size() < kNotesPerWindow) notes_.push_back(line);
  else ++notes_dropped_;
}

// Build 3 (7b): a sun's pass's GPU time as its record comes back. A spike (PassTimes) is noted with the capture's state
// and starts a check now (at most one in kSpikeCheckFrames), so that the check samples the frames of the spike.
void Manager::Impl::SunPassTimed(double ms, uint64_t frame) {
  if (!pass_times_.Add(ms)) return;
  ++stats_.pass_spikes;
  const bool start = settings_.spike_checks && !check_wanted_ && !check_recorded_ && !pending_check_.sampled &&
                     (last_spike_check_ == 0 || frame_ - last_spike_check_ >= kSpikeCheckFrames);
  if (start) {
    check_wanted_ = true;
    last_spike_check_ = frame_;
    ++stats_.spike_checks;
  }
  if (spike_notes_ >= kSpikeNotesPerWindow) return;
  ++spike_notes_;
  uint32_t in_use = 0, building = 0;
  for (const auto& [fp, g] : groups_) {
    in_use += g.active.stage == Stage::kComplete;
    building += g.next.stage != Stage::kNone;
  }
  const Scene& last = scenes_[(scene_next_ + kSceneRegions - 1) % kSceneRegions];
  char line[400];
  snprintf(line, sizeof(line),
           "Spike: the sun's pass took %.2f ms in our frame %llu, the recent passes' median %.2f ms; %s. The capture "
           "then: %zu groups (%u in use, %u building), the last scene %u environment and %u character and prop "
           "instances.",
           ms, static_cast<unsigned long long>(frame), pass_times_.median(),
           start ? "a check started" : "no check (one in flight or lately)", groups_.size(), in_use, building,
           last.environment, last.draws);
  Note(line);
}

const char* Manager::Impl::PathName(uint8_t path) {
  switch (path) {
    case kPathSun:
      return "in the batch at a sun's draw";
    case kPathPresent:
      return "in a batch at a present";
    case kPathCheck:
      return "in a check's own batch";
    default:
      return "in its own list";
  }
}

// A draw ring instance as its batch wrote it (build 3 (7)), and its section now.
std::string Manager::Impl::DescribeRing(const RingInfo& r) const {
  if (r.key == 0) return "an instance no batch wrote";
  char line[560];
  if (r.character == 2) {  // build 3 (5d): a character's BLAS
    const auto c = characters_.find(r.key);
    snprintf(
        line, sizeof(line),
        "a character (its key %016llx) of %u section%s and %u triangles, %s %s, our frame %llu, from list %llu "
        "(%s)",
        static_cast<unsigned long long>(r.key), c != characters_.end() ? c->second.sections : 0u,
        c != characters_.end() && c->second.sections == 1 ? "" : "s", r.triangles,
        r.work == 0   ? "kept"
        : r.work == 1 ? "refit"
                      : "built",
        PathName(r.path), static_cast<unsigned long long>(r.frame), static_cast<unsigned long long>(r.serial),
        c == characters_.end() ? "dropped since" : ("built in our frame " + std::to_string(c->second.built)).c_str());
    return line;
  }
  const auto s = sections_.find(r.key);
  // Session 109: which of the game's passes drew it (a shadow pass draws what the view may not show), and its material.
  char drawn[240] = "";
  if (s != sections_.end()) {
    const auto ago = [&](uint64_t f, char* out, size_t size) {
      if (f == 0) snprintf(out, size, "never");
      else snprintf(out, size, "%llu draw frames ago", static_cast<unsigned long long>(draw_frames_ - f));
    };
    char base[40], shadow[40];
    ago(s->second.last_base, base, sizeof(base));
    ago(s->second.last_shadow, shadow, sizeof(shadow));
    snprintf(drawn, sizeof(drawn),
             "; taken from a base pass %s, from a shadow pass %s; in the game it %s, %s%s; pixel shader %016llx", base,
             shadow, s->second.game_casts ? "casts" : "casts nothing",
             s->second.game_masked ? "cut out by its mask"
             : s->second.may_mask  ? "cut out by a mask we did not find"
                                   : "not cut out",
             s->second.game_masked && s->second.opaque ? " (ours still solid)" : "",
             static_cast<unsigned long long>(s->second.material));
  }
  snprintf(line, sizeof(line), "a %s's section %016llx of %u triangles, %s %s, our frame %llu, from list %llu (%s%s)",
           r.character ? "character" : "prop", static_cast<unsigned long long>(r.key), r.triangles,
           r.work == 0   ? "kept"
           : r.work == 1 ? "refit"
                         : "built",
           PathName(r.path), static_cast<unsigned long long>(r.frame), static_cast<unsigned long long>(r.serial),
           s == sections_.end() ? "dropped since" : ("built in our frame " + std::to_string(s->second.built)).c_str(),
           drawn);
  return line;
}

std::vector<Manager::NamedBuffer> Manager::Impl::NamedBuffers() const {
  std::vector<NamedBuffer> named;
  const auto add = [&](ID3D12Resource* r, const wchar_t* name) {
    if (r != nullptr) named.push_back({r, name});
  };
  add(copies_, L"FF7RT copies");
  add(work_, L"FF7RT work");
  add(soup_, L"FF7RT soup");
  add(soup_uv_, L"FF7RT soup UVs");
  add(masks_, L"FF7RT masks");
  add(albedo_, L"FF7RT albedo tiles");
  add(albedo_records_, L"FF7RT albedo records");
  add(section_albedo_, L"FF7RT section albedo");
  add(records_, L"FF7RT mesh records");
  add(blas_, L"FF7RT BLAS pool");
  add(scratch_, L"FF7RT BLAS scratch");
  add(survey_, L"FF7RT survey records");
  add(readback_, L"FF7RT readback");
  add(bulk_, L"FF7RT bulk readback");
  add(upload_, L"FF7RT upload");
  add(draw_instances_, L"FF7RT draw ring");
  add(stage_, L"FF7RT staging ring");
  add(batch_upload_, L"FF7RT batch upload");
  add(scene_instances_, L"FF7RT scene instances");
  add(scene_tables_, L"FF7RT scene tables");
  add(scene_blocks_, L"FF7RT scene blocks");
  for (ID3D12Resource* t : scene_tlas_) add(t, L"FF7RT scene TLAS");
  add(scene_tlas_scratch_, L"FF7RT scene TLAS scratch");
  add(check_frame_, L"FF7RT check frame");
  return named;
}

// After device removal even a persistent mapping may be unreadable. Never lose the DRED report for it.
static bool ReadCheckpoint(const void* bytes, uint32_t count, survey::SurveyRecord* record) {
  __try {
    return survey::Parse(bytes, count, record);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
}

std::string Manager::Impl::DecodeCheckpoints() const {
  std::unique_lock lock(mutex_, std::try_to_lock);
  if (!lock || !readback_bytes_) return {};
  std::string text;
  for (uint32_t i = 0; i < kSlots; ++i) {
    const Slot& s = slots_[i];
    if (s.state == SlotState::kFree || !s.decode_mask) continue;
    survey::SurveyRecord record;
    if (!ReadCheckpoint(readback_bytes_ + size_t{i} * survey::kRecordStride, static_cast<uint32_t>(s.requests.size()),
                        &record) ||
        record.kind != s.kind)
      continue;
    for (size_t r = 0; r < s.requests.size(); ++r) {
      if ((s.decode_mask & (1u << r)) == 0) continue;
      const uint32_t* c = record.request_counters[r];
      const uint32_t element = record.request_element[r];
      char line[224];
      snprintf(line, sizeof(line),
               "\n- GPU survey at present %llu slot %u #%zu %s status %u element %u stored %u inactive %u stale %u.",
               static_cast<unsigned long long>(s.frame), i, r, Hex(s.requests[r].first).c_str(),
               record.request_status[r], element, c[2], c[1], c[4]);
      text += line;
    }
  }
  return text;
}

std::string Manager::Impl::DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va) {
  const auto narrow = [](const wchar_t* w) {
    std::string s;
    for (; *w != 0; ++w) s += static_cast<char>(*w);
    return s;
  };
  const auto hex = [](uint64_t v) {
    char t[24];
    snprintf(t, sizeof(t), "0x%llx", static_cast<unsigned long long>(v));
    return std::string(t);
  };
  std::string past;
  uint64_t past_by = ~uint64_t{0};
  for (const NamedBuffer& b : NamedBuffers()) {
    const uint64_t base = b.resource->GetGPUVirtualAddress(), size = b.resource->GetDesc().Width;
    if (va >= base + size) {
      if (va - (base + size) < past_by) {
        past_by = va - (base + size);
        past = narrow(b.name);
      }
      continue;
    }
    if (va < base) continue;
    const uint64_t offset = va - base;
    std::string text = "in " + narrow(b.name) + " at " + hex(offset) + " of " + hex(size);
    if (b.resource != blas_ && b.resource != soup_ && b.resource != soup_uv_) return text;
    // Whose range: the lock, if it comes within a second (the device is gone; a thread may hold it).
    std::unique_lock lock(mutex_, std::defer_lock);
    for (int i = 0; i < 100 && !lock.try_lock(); ++i) Sleep(10);
    if (!lock.owns_lock()) return text + " (its owner not looked up: the capture was busy)";
    const bool in_blas = b.resource == blas_;
    const uint64_t at = in_blas ? offset : offset / (b.resource == soup_ ? 36 : 12);  // bytes, or a soup triangle
    const auto within = [&](const Range& r) {
      return r.bytes != 0 && at >= r.offset && at < uint64_t{r.offset} + r.bytes;
    };
    for (const auto& [fingerprint, g] : groups_)
      for (const Generation* gen : {&g.active, &g.next}) {
        const char* which = gen == &g.active ? "in use" : "being built";
        for (size_t p = 0; in_blas && p < gen->blas.size(); ++p)
          if (within(gen->blas[p]))
            return text + ": the BLAS of environment group " + hex(fingerprint) + "'s generation " +
                   std::to_string(gen->serial) + " (" + which + "), prefab " + std::to_string(p);
        for (size_t i = 0; !in_blas && i < gen->soup.size(); ++i)
          if (within(gen->soup[i]))
            return text + ": environment group " + hex(fingerprint) + "'s generation " + std::to_string(gen->serial) +
                   " (" + which + "), its triangle " +
                   std::to_string(at - gen->soup[i].offset + gen->decode.soup.pieces[i].first);
      }
    for (const auto& [key, c] : characters_)
      if (in_blas && (within(c.blas) || within(c.prior)))
        return text + ": " + (within(c.blas) ? "the BLAS" : "the prior BLAS") + " of a character (its key " + hex(key) +
               ", " + std::to_string(c.sections) + " sections, built in our frame " + std::to_string(c.built) + ")";
    for (const auto& [key, s] : sections_) {
      if (in_blas && (within(s.blas) || within(s.prior)))
        return text + ": " + (within(s.blas) ? "the BLAS" : "the prior BLAS") + " of section " + hex(key) + " (" +
               std::to_string(s.triangles) + " triangles, built in our frame " + std::to_string(s.built) + ")";
      if (!in_blas && within(s.soup))
        return text + ": section " + hex(key) + "'s triangle " + std::to_string(at - s.soup.offset);
    }
    return text + ": no live owner (a freed range)";
  }
  return past.empty() ? "not in a buffer of ours"
                      : "not in a buffer of ours (" + hex(past_by) + " bytes past the end of " + past + ")";
}

// ---------------------------------------------------------------------------------------------------------------
// Our own command lists at a present, and a list's readbacks

bool Manager::Impl::CreateOwnList(OwnList* own, std::string* error) {
  for (ID3D12CommandAllocator*& allocator : own->allocators)
    if (FAILED(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))) {
      *error = "our command allocators could not be created";
      return false;
    }
  ID3D12GraphicsCommandList* list = nullptr;
  if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, own->allocators[0], nullptr,
                                        IID_PPV_ARGS(&list))) ||
      FAILED(list->QueryInterface(IID_PPV_ARGS(&own->list)))) {
    compute::Release(list);
    *error = "our command list could not be created";
    return false;
  }
  list->Release();
  own->list->Close();
  return true;
}

void Manager::Impl::ReleaseOwnList(OwnList* own) {
  compute::Release(own->list);
  for (ID3D12CommandAllocator* allocator : own->allocators) compute::Release(allocator);
  *own = OwnList{};
}

ID3D12GraphicsCommandList4* Manager::Impl::OpenOwnList(OwnList* own, ID3D12CommandQueue* queue) {
  if (own->list == nullptr || queue == nullptr) return nullptr;
  const uint32_t a = own->next;
  if (own->queues[a] != nullptr) {  // its last list still on the GPU
    const auto q = queues_.find(own->queues[a]);
    if (q != queues_.end() && q->second.fence->GetCompletedValue() < own->values[a]) return nullptr;
  }
  Queue& q = queues_[queue];
  if (q.frequency == 0 && FAILED(queue->GetTimestampFrequency(&q.frequency))) q.frequency = 0;
  if (q.fence == nullptr && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence))))
    return nullptr;
  if (FAILED(own->allocators[a]->Reset()) || FAILED(own->list->Reset(own->allocators[a], nullptr))) return nullptr;
  gpu_crash::TheCrumbs(own->list).Begin(own->list);
  return own->list;
}

bool Manager::Impl::SubmitOwnList(OwnList* own, ID3D12CommandQueue* queue, ListWork* work) {
  gpu_crash::Mark(own->list, gpu_crash::Marker::kCloseReadbacks);
  RecordReadbacks(own->list, work);
  ReturnToCommon(own->list, work);
  if (!gpu_crash::CloseForSubmit(own->list)) {
    ResetLocked(work);  // the slots, their readbacks, a scene's table region
    return false;
  }
  for (const uint32_t r : work->records) SubmitMeshletList(r);
  ID3D12CommandList* lists[] = {own->list};
  queue->ExecuteCommandLists(1, lists);
  Queue& q = queues_[queue];
  for (const uint32_t r : work->records) {
    slots_[r].state = SlotState::kSubmitted;
    slots_[r].queue = queue;
    q.submitted.push_back(r);
  }
  const uint32_t a = own->next;
  own->queues[a] = queue;
  own->values[a] = q.value + 1;  // signalled at this present
  own->next = (a + 1) % kOwnAllocators;
  return true;
}

void Manager::Impl::RecordReadbacks(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (work->records.empty()) return;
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
}

bool Manager::Impl::AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, uint32_t serial,
                            const Range& source) {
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
// A list's close, submission and reset

namespace {

bool HasHeap(ID3D12DescriptorHeap* const* heaps, size_t count, ID3D12DescriptorHeap* heap) {
  for (size_t i = 0; i < count; ++i)
    if (heaps[i] == heap) return true;
  return false;
}

}  // namespace

bool Manager::Impl::ReplayKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps,
                               size_t count) {
  std::lock_guard lock(mutex_);
  if (readback_bytes_ == nullptr || heaps == nullptr) {
    work->bases.clear();
    work->masked.clear();
    work->materials.clear();
    return false;
  }
  const CpuTimer cpu(&stats_.cpu_ns[kCpuClose]);
  const size_t before = work->records.size();
  const bool recorded = RecordKept(list, work, heaps, count);
  stats_.replays_early += work->records.size() - before;
  return recorded;
}

void Manager::Impl::DropKept(ListWork* work) {
  std::lock_guard lock(mutex_);
  stats_.replays_dropped += work->bases.size() + work->masked.size() + work->materials.size();
  work->bases.clear();
  work->masked.clear();
  work->materials.clear();
}

bool Manager::Impl::RecordKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps,
                               size_t heap_count) {
  const bool early = heaps != nullptr;  // before a compute dispatch of the game's: its heaps stay bound
  const size_t records_before = work->records.size();
  // The base pass and shadow mesh surveys, with the building generations' size and decode requests (when they or the
  // survey of every dispatch are due).
  ID3D12DescriptorHeap* bound = nullptr;
  uint32_t timing = kNoWord;
  std::string trail;  // with the GPU crash report on: what each survey replays (gpu_crash::Trail)
  gpu_crash::Mark(list, gpu_crash::Marker::kCloseSurveys);
  for (size_t b = 0; b < work->bases.size(); ++b) {
    const ListWork::Base& base = work->bases[b];
    const bool shadow = base.game.kind == PassKind::kShadowMesh;
    if (shadow ? !wants_[kS] : !base_surveys_) continue;
    if (early && !HasHeap(heaps, heap_count, base.heap)) {
      ++stats_.replays_dropped;
      continue;
    }
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) break;
    if (timing == kNoWord) timing = BeginTiming(list);
    Slot& s = slots_[slot];
    s.kind = base.game.kind;
    s.texcoords = base.game.uv_sets != 0;
    uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
    survey::Outputs out;
    // Only at close can we change heaps without invalidating live graphics tables.
    s.owned_uv = out.owned_uv = settings_.owned_uv && !early && s.texcoords;
    out.inspect_views = settings_.inspect_views != nullptr || settings_.owned_uv;
    out.split_decode = gpu_crash::DredOn() || out.inspect_views;
    if (out.inspect_views || settings_.wind_views) s.views = base.views;
    out.checkpoint_source = survey_;
    out.checkpoint_target = readback_;
    out.residency_offset = kSlots * survey::kRecordStride;
    out.residency_bytes = kStatusBytes;
    const auto source = !shadow       ? DecodeBatches::kBase
                        : s.texcoords ? DecodeBatches::kShadow
                                      : DecodeBatches::kShadowNoUv;
    for (auto [fp, ticket] : decode_batches_.batch[source]) {
      auto it = groups_.find(fp);
      if (it == groups_.end()) continue;
      Generation& n = it->second.next;
      const survey::DecodeRequest* r = n.stage == Stage::kSize && n.size.mode == 1       ? &n.size
                                       : n.stage == Stage::kDecode && n.decode.mode == 2 ? &n.decode
                                                                                         : nullptr;
      if (r == nullptr || r->ticket != ticket || (r->mode == 2 && n.guarded_frame != frame_)) continue;
      // An unchecked completion may have come from a UV-less dispatch. The winning record
      // overrides this conservative fallback when it arrives first.
      if (r->mode == 2 && !s.texcoords) n.uv_less = true;
      // A size goes in only with the read of its triangle counts (read in the same list, after it).
      if (r->mode == 1 &&
          !AddBulk(slot, Bulk::What::kTriangles, fp, n.serial, {n.mesh_triangles.offset, 4 * r->mesh_count}))
        continue;
      survey::AddDecodeRequest(requests, out, *r);
      s.requests.push_back({fp, r->ticket});
      if (gpu_crash::DredOn()) {
        trail += " {" + Hex(fp) + (r->mode == 1 ? " size " : " decode ") + std::to_string(frame_ - n.since);
        if (r->mode == 2) {
          s.decode_mask |= 1u << (out.request_count - 1);
          const auto grid = survey::GridFor(r->entry_count);
          trail += " #" + std::to_string(out.request_count - 1) + " entries " + std::to_string(r->entry_count) +
                   " grid " + std::to_string(grid.x) + "x" + std::to_string(grid.y) + " tiles " +
                   std::to_string((r->soup_triangles + survey::kUvTile - 1) / survey::kUvTile);
        }
        trail += "}";
      }
    }
    if (!early && base.heap != bound) {
      ID3D12DescriptorHeap* own[] = {base.heap};
      list->SetDescriptorHeaps(1, own);
      bound = base.heap;
    }
    Use(list, survey_, &work->survey, ListWork::State::kUav);
    Use(list, work_, &work->work, ListWork::State::kUav);
    if (!s.requests.empty()) {
      Use(list, soup_, &work->soup, ListWork::State::kUav);
      Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
    }
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = work_->GetGPUVirtualAddress();
    out.arena_bytes = work_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
    if (!s.requests.empty()) {
      out.soup = soup_->GetGPUVirtualAddress();
      out.soup_uv = soup_uv_->GetGPUVirtualAddress();
      out.soup_triangles = soup_triangles_;
      Use(list, copies_, &work->copies, ListWork::State::kRead);  // the requests' cull data (build 3 (7c))
      out.copies = copies_->GetGPUVirtualAddress();
      out.copies_bytes = copies_bytes_;
    }
    survey::Record(list, base.game, out);
    if (wind_pso_ && !wind_cached_ && settings_.wind_views && !shadow && !out.owned_uv && base.views &&
        base.views->wind) {
      const auto& wind = *base.views->wind;
      const UINT increment = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      for (UINT e = 0; e < survey::kElements; ++e) {
        if (!settings_.wind_views->PalmAtReplay(wind, e)) continue;
        if (wind_publish_) {
          // Only the measured mip-zero runs use these two complete ranges of deformation indices.
          const auto group = groups_.find(0xa5196a80fd778f3eull);
          if (group == groups_.end()) break;
          const auto& active = group->second.active;
          if (active.stage != Stage::kComplete || active.triangles.size() != 12 || active.triangles[2] != 50344 ||
              active.triangles[3] != 9591)
            break;
        }
        // kBase table order in game_passes.cpp. Start each array at the selected descriptor.
        const auto& game = base.game;
        D3D12_GPU_DESCRIPTOR_HANDLE tables[8] = {game.tables[0], game.tables[1],   game.tables[3],   game.tables[4],
                                                 game.tables[5], {wind.tables[0]}, {wind.tables[1]}, {wind.tables[2]}};
        for (UINT i = 2; i < 8; ++i) tables[i].ptr += UINT64{e} * increment;
        wind_probe::Record(list, wind_root_, wind_pso_, tables, out.survey + out.survey_offset, game.globals, wind.view,
                           e, wind_publish_, out.arena + wind_cache_.offset);
        break;
      }
    }
    if (out.owned_uv) bound = nullptr;  // the next survey must rebind its heap
    work->records.push_back(slot);
    ++stats_.surveys[Index(base.game.kind)];
    if (gpu_crash::DredOn()) {
      char item[240];
      snprintf(item, sizeof(item), " [%zu %s%s slot %u heap %p tables %llx %llx %llx b0 %llx b2 %llx]", b,
               base.game.kind == PassKind::kShadowMesh ? "shadow" : "base", s.texcoords ? " uv" : "", slot,
               static_cast<void*>(base.heap), static_cast<unsigned long long>(base.game.tables[0].ptr),
               static_cast<unsigned long long>(base.game.tables[1].ptr),
               static_cast<unsigned long long>(base.game.tables[2].ptr),
               static_cast<unsigned long long>(base.game.globals), static_cast<unsigned long long>(base.game.groups));
      trail += item;
      if (out.split_decode) {
        size_t count = 0;
        PassResources(base.game.kind, &count);
        const size_t uv = count - 1;  // UVs follow the copyable arrays for both mesh passes
        trail += " tiled-decode uv-table " + Hex(base.game.tables[uv].ptr);
        if (out.inspect_views) trail += out.owned_uv ? " owned-uv" : " inspect-only";
      }
    }
  }
  if (!trail.empty()) {
    char head[128];
    snprintf(head, sizeof(head), "list %p at present %llu, %s:", static_cast<void*>(list),
             static_cast<unsigned long long>(frame_), early ? "before a compute dispatch of the game's" : "its close");
    gpu_crash::Trail(head + trail);
  }
  EndTiming(list, work, timing, kBaseSurveys);
  bool recorded = work->records.size() != records_before;
  work->bases.clear();
  gpu_crash::Mark(list, gpu_crash::Marker::kCloseCaptures);
  recorded |= RecordCaptures(list, work, CaptureKind::kMasks, heaps, heap_count);
  work->masked.clear();
  recorded |= RecordCaptures(list, work, CaptureKind::kAlbedo, heaps, heap_count);
  work->materials.clear();
  return recorded;
}

void Manager::Impl::AtClose(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::unique_lock lock(mutex_);
  if (readback_bytes_ == nullptr) return;
  ID3D12Resource* stage_res = stage_;
  ID3D12Resource* masks_res = masks_;
  ID3D12Resource* places_res = places_;
  {
    const CpuTimer cpu(&stats_.cpu_ns[kCpuClose]);
    // 1. The surveys and captures of the mesh pass dispatches still kept (those before a compute dispatch of the
    // game's ran there: ReplayKept), each with its own descriptor heap bound: nothing of the game's follows. For the
    // other work below a close is enough.
    RecordKept(list, work, nullptr, 0);
    RecordRecords(list, work);
    // 2. Cuts due; prefab reads due (read with the records below).
    gpu_crash::Mark(list, gpu_crash::Marker::kCloseCuts);
    uint32_t timing = kNoWord;
    uint32_t read_slot = kSlots;
    for (auto& [fp, g] : groups_) {
      if (CopiesDone(g) && g.next.stage == Stage::kCopying) {
        if (timing == kNoWord) timing = BeginTiming(list);
        RecordCut(list, g, work);
      }
      if (!g.copy[kC].done || g.prefabs_requested) continue;
      if (g.counts[kC][1] == 0) {  // no prefabs
        g.prefabs_requested = g.prefabs_known = true;
        g.lod_prefabs = false;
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
    // 3. BLAS builds due; stage draws prep (deduplicate + allocate staging slots under mutex_).
    gpu_crash::Mark(list, gpu_crash::Marker::kCloseBlas);
    RecordCompaction(list, work);
    RecordBlas(list, work);
    RecordMeshletBuilds(list, work);
    if (!work->draws.empty()) StageDrawsPrep(work);
  }
  // Record the staging GPU dispatches unlocked (100% thread-private to `list` and `work`), avoiding cross-thread lock
  // contention across Unreal's parallel command-list recording workers.
  if (!work->draws.empty() || !work->stage_masks.empty() || !work->stage_uvs.empty()) {
    lock.unlock();
    gpu_crash::Mark(list, gpu_crash::Marker::kCloseStage);
    StageDrawsRecord(list, work, stage_res, masks_res, places_res);
    lock.lock();
    if (readback_bytes_ == nullptr) return;
  }
  {
    const CpuTimer cpu(&stats_.cpu_ns[kCpuClose]);
    if (!work->meshlets.empty() && !RecordMeshletProps(list, work)) ++stats_.meshlet_skipped;
    if (!work->draws.empty()) {
      const uint64_t key = work->draws.front().view_key;
      bool recorded = key == 0;
      for (const Scene& sc : scenes_) recorded = recorded || sc.view_key == key;
      if (recorded) {
        ++stats_.draw_lists_in_place;
        gpu_crash::Mark(list, gpu_crash::Marker::kCloseDraws);
        ProcessDraws(list, work);
      } else {
        KeepDraws(work);
      }
    }
    // 4. The check's sample.
    // The sample only in a frame whose characters and props are being recorded, the non-casters too, in every list of
    // it: wanted since a present (the check is asked for between presents) and of a frame index at least
    // check_first_frame_ (lists of the frames before may have closed before the request). Frames not known: as soon as
    // draws are wanted.
    const uint32_t sample_frame = work->depth.view_frame;
    const bool frame_ok =
        sample_frame == kNoWord || !view_frame_known_ ||
        (check_first_frame_ != kNoWord && static_cast<int32_t>(sample_frame - check_first_frame_) >= 0);
    if (check_wanted_ && !check_recorded_ && draws_wanted_ && frame_ok && work->depth.depth != nullptr &&
        work->depth.view != 0 && work->depth.globals != 0) {
      if (work->depth_touched) {
        ++stats_.check_skipped_touched;
      } else {
        gpu_crash::Mark(list, gpu_crash::Marker::kCloseCheck);
        RecordSample(list, work);
      }
    }
    // 5. Readbacks: the timings into the list's first record, the records, then the range reads.
    gpu_crash::Mark(list, gpu_crash::Marker::kCloseReadbacks);
    RecordReadbacks(list, work);
  }
  lock.unlock();
  ReturnToCommon(list, work);
}

// Build 3 (5b): the list's draws kept for its view's batch, under a serial of the list's own.
void Manager::Impl::KeepDraws(ListWork* work, bool at_light) {
  const uint64_t key = work->draws.front().view_key;
  auto k = std::find_if(kept_.begin(), kept_.end(), [&](const KeptDraws& x) { return x.view_key == key; });
  if (k == kept_.end()) {
    if (kept_.size() >= kMaxKeptViews) {  // the oldest view's never taken
      stats_.draws_kept_dropped += kept_.front().draws.size();
      RecycleKept(kept_.front());
      kept_.erase(kept_.begin());
    }
    KeptDraws fresh;
    fresh.view_key = key;
    fresh.view_frame = work->draws.front().view_frame;
    fresh.kept = frame_;
    if (!kept_spare_.empty()) {  // a view's vectors from before, with their storage (build 3 (5f))
      fresh.draws.swap(kept_spare_.back().draws);
      fresh.serials.swap(kept_spare_.back().serials);
      fresh.submitted_characters = std::move(kept_spare_.back().submitted_characters);
      kept_spare_.pop_back();
    }
    kept_.push_back(std::move(fresh));
    k = kept_.end() - 1;
  }
  const uint64_t serial = ++list_serial_;
  if (at_light) {
    work->light_serial = serial;
    work->light_view_key = key;
    work->light_view_frame = work->draws.front().view_frame;
  } else {
    work->kept_serial = serial;
    work->draw_view_key = key;
    work->draw_view_frame = work->draws.front().view_frame;
  }
  kept_lists_[serial] = {frame_, kNoFrame, static_cast<uint32_t>(work->draws.size()), nullptr};
  for (DrawRecord& r : work->draws) {
    k->draws.push_back(std::move(r));
    k->serials.push_back(serial);
  }
  stats_.draws_kept += work->draws.size();
  work->draws.clear();
}

// Build 3 (5f): a view's kept draws taken or dropped: its vectors, emptied, go to the spares (a few at most).
void Manager::Impl::RecycleKept(KeptDraws& k) {
  if (kept_spare_.size() >= kMaxKeptViews) return;
  KeptDraws spare;
  k.draws.clear();
  k.serials.clear();
  k.submitted_characters.Clear();
  spare.draws.swap(k.draws);
  spare.serials.swap(k.serials);
  spare.submitted_characters = std::move(k.submitted_characters);
  kept_spare_.push_back(std::move(spare));
}

void Manager::Impl::ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work) {
  const std::pair<ID3D12Resource*, ListWork::State*> tracked[] = {{survey_, &work->survey},
                                                                  {copies_, &work->copies},
                                                                  {work_, &work->work},
                                                                  {soup_, &work->soup},
                                                                  {soup_uv_, &work->soup_uv},
                                                                  {masks_, &work->masks},
                                                                  {records_, &work->records_state},
                                                                  {albedo_, &work->albedo},
                                                                  {albedo_records_, &work->albedo_records},
                                                                  {section_albedo_, &work->sections},
                                                                  {scene_instances_, &work->scene_instances},
                                                                  {draw_instances_, &work->draw_instances},
                                                                  {stage_, &work->stage},
                                                                  {places_, &work->places}};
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

void Manager::Impl::AtExecute(ID3D12CommandQueue* queue, ListWork* work) {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuSubmit]);
  // Stage 2, frames and views by the View's contents: the scenes recorded in this list take their characters and props
  // now (build 3 (2)), before the GPU runs it: those of the lists of their view submitted so far, which run before it
  // on the queue, whenever they were recorded (Unreal may record the lighting before it submits a frame's character
  // lists, session 15), in this list's own batch at the sun's draw (build 3 (5b)) or in themselves; not this list's
  // own draws, whose instances are written at its close, after its sun's draw. Its draws from before its light draw
  // were batched there (KeepOwnDraws): their instances are written before its scenes' gathers, so they join first.
  if (work->light_serial != 0) SubmitKept(work->light_serial, work->light_view_key, queue);
  for (uint32_t r = 0; r < kSceneRegions; ++r) {
    const Scene& sc = scenes_[r];
    if (!sc.filled && sc.record < kSlots && slots_[sc.record].use == sc.record_use &&
        std::find(work->records.begin(), work->records.end(), sc.record) != work->records.end())
      FillScene(r);
  }
  // Then this list's characters and props with their view, for the scenes of that view submitted later (built at a
  // sun's draw, or by the check); the newest View frame index submitted (the check's: is its frame's sun's draw past?);
  // the base pass's $Globals (the environment's origin); the queue of the check's sample.
  const auto newer = [&](uint32_t f) {
    if (f == kNoWord) return;
    if (!view_frame_known_ || static_cast<int32_t>(f - newest_view_frame_) > 0) newest_view_frame_ = f;
    view_frame_known_ = true;
  };
  newer(work->depth.view_frame);
  if (work->light_serial != 0) newer(work->light_view_frame);
  // A list of the view of a scene whose list is submitted already runs after it, not in it: late, noted.
  const auto late = [&](uint32_t count, const char* what) {
    for (const Scene& sc : scenes_) {
      if (sc.view_key != work->draw_view_key || !sc.filled) continue;
      ++stats_.late_draw_lists;
      if (late_notes_ < kLateNotesPerWindow) {  // what it is, to find why
        ++late_notes_;
        char line[400];
        snprintf(line, sizeof(line),
                 "Late list: %u character and prop %s of frame %u (%s), submitted after its view's scene's list "
                 "(%llu presents after the scene was recorded, with %u of them); the newest frame index submitted %u.",
                 count, what, work->draw_view_frame,
                 work->depth.globals != 0 ? "with a base pass dispatch" : "no base pass dispatch",
                 static_cast<unsigned long long>(frame_ - sc.built), sc.draws, newest_view_frame_);
        Note(line);
      }
    }
  };
  if (work->draw_count != 0 && work->draw_view_key != 0) {  // processed in itself: its block, now submitted
    newer(work->draw_view_frame);
    late(work->draw_count, "instances");
    draw_blocks_.push_back({work->draw_first, work->draw_count, work->draw_view_key, frame_, 0, frame_});
  }
  if (work->kept_serial != 0) {  // kept for its view's batch (build 3 (5b)): its batch's blocks join scenes from now
    newer(work->draw_view_frame);
    const auto kl = kept_lists_.find(work->kept_serial);
    if (kl != kept_lists_.end()) late(kl->second.draws, "draws (kept for the batch)");
    SubmitKept(work->kept_serial, work->draw_view_key, queue);
  }
  std::erase_if(draw_blocks_, [&](const DrawBlock& b) { return frame_ - b.made >= kDrawBlockPresents; });
  if (draw_blocks_.size() > kMaxDrawBlocks)
    draw_blocks_.erase(draw_blocks_.begin(), draw_blocks_.begin() + (draw_blocks_.size() - kMaxDrawBlocks));
  if (work->depth.globals != 0) {  // a base pass list: the environment's place for the scenes from now on
    env_globals_ = work->depth.globals;
    env_origin_read_ = work->depth.origin_read;
    memcpy(env_origin_, work->depth.origin, sizeof(env_origin_));
    env_base_frame_ = frame_;
  }
  if (work->check_sampled && pending_check_.sampled) {
    pending_check_.queue = queue;
    pending_check_.submitted_frame = frame_;
  }
  if (!work->records.empty()) {
    for (const uint32_t slot : work->records) SubmitMeshletList(slot);
    Queue& q = queues_[queue];
    if (q.frequency == 0 && FAILED(queue->GetTimestampFrequency(&q.frequency))) q.frequency = 0;
    if (q.fence == nullptr && FAILED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence)))) {
      for (const uint32_t slot : work->records) slots_[slot].state = SlotState::kFree;
    } else {
      for (const uint32_t slot : work->records) {
        if (slots_[slot].views && settings_.inspect_views) settings_.inspect_views->Submit(*slots_[slot].views);
        if (slots_[slot].views && settings_.wind_views) settings_.wind_views->Submit(*slots_[slot].views);
        slots_[slot].state = SlotState::kSubmitted;
        slots_[slot].queue = queue;
        slots_[slot].submit_order = next_submit_order_++;
        q.submitted.push_back(slot);
      }
    }
  }
  work->Clear();
}

void Manager::Impl::SubmitKept(uint64_t serial, uint64_t view_key, ID3D12CommandQueue* queue) {
  const auto kl = kept_lists_.find(serial);
  if (kl != kept_lists_.end()) {
    kl->second.submitted = frame_;
    kl->second.queue = queue;
  }
  for (KeptDraws& k : kept_) {
    if (k.view_key != view_key) continue;
    for (size_t i = 0; i < k.draws.size(); ++i) {
      if (k.serials[i] != serial) continue;
      const DrawRecord& d = k.draws[i];
      if (d.skinned && d.primitive != 0 && d.stage != DrawRecord::kNoStage)
        k.submitted_characters.Insert((d.primitive * 0x9E3779B97F4A7C15ull) ^ d.section);
    }
    break;
  }
  for (DrawBlock& b : draw_blocks_)
    if (b.serial == serial && b.submitted == kNoFrame) b.submitted = frame_;
}

void Manager::Impl::DropKept(uint64_t serial) {
  for (KeptDraws& k : kept_) {
    size_t out = 0;
    for (size_t i = 0; i < k.draws.size(); ++i) {
      if (k.serials[i] == serial) {
        ++stats_.draws_kept_dropped;
        continue;
      }
      if (out != i) {
        k.draws[out] = std::move(k.draws[i]);
        k.serials[out] = k.serials[i];
      }
      ++out;
    }
    k.draws.resize(out);
    k.serials.resize(out);
  }
  kept_lists_.erase(serial);
}

void Manager::Impl::AtReset(ListWork* work) {
  std::lock_guard lock(mutex_);
  ResetLocked(work);
}

// The work of a list that will not run (reset or destroyed without being submitted, or our own list
// that failed): its records freed, and what it would have done planned again.
void Manager::Impl::ResetLocked(ListWork* work) {
  if (work->check_sampled && pending_check_.sampled) {  // its sample never runs
    pending_check_ = PendingCheck{};
    check_recorded_ = false;
  }
  // Its kept draws are of no frame now (blocks a batch made of them never join a scene).
  if (work->kept_serial != 0) DropKept(work->kept_serial);
  if (work->light_serial != 0) DropKept(work->light_serial);
  for (const uint64_t fingerprint : work->mesh_records) {
    const auto it = groups_.find(fingerprint);
    if (it == groups_.end()) continue;
    Generation& a = it->second.active;
    a.records_masks = a.records_albedo = kNoWord;
    a.records_written = false;
  }
  for (const uint32_t slot : work->records) {
    Slot& s = slots_[slot];
    if (s.state != SlotState::kRecorded) continue;
    // Work that will not run: record it again later.
    for (const Range& r : s.scratch) scratch_alloc_.FreeNow(r);
    FinishMeshletList(s, false);
    if (s.purpose == Purpose::kCut) {
      const auto it = groups_.find(s.fingerprint);
      if (it != groups_.end() && it->second.next.serial == s.serial && it->second.next.stage == Stage::kCut)
        Enter(it->second.next, Stage::kCopying);
    } else if (s.purpose == Purpose::kBlas) {
      FinishCompactions(s, false);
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
        UndoBuild(it->second, it->second.prior.bytes != 0);  // (its list never ran, no other list took it)
      }
      for (const uint64_t key : s.characters) {  // build 3 (5d): as the sections'
        const auto it = characters_.find(key);
        if (it == characters_.end() || it->second.build_slot != slot || it->second.build_use != s.use) continue;
        UndoCharacterBuild(it->second, it->second.prior.bytes != 0);
      }
    } else if (s.purpose == Purpose::kScene) {
      if (s.table_region != kNoWord) free_table_regions_.push_back(s.table_region);  // the GPU never read it
      for (Scene& sc : scenes_)
        if (sc.record == slot && sc.record_use == s.use) sc = Scene{};  // never built
    }
    for (const Bulk& b : s.bulk) {
      bulk_alloc_.FreeNow(b.readback);  // never copied into
      if (b.what == Bulk::What::kMaskList || b.what == Bulk::What::kAlbedoList) {
        const auto it = groups_.find(b.fingerprint);
        const CaptureKind kind = b.what == Bulk::What::kMaskList ? CaptureKind::kMasks : CaptureKind::kAlbedo;
        if (it != groups_.end() &&
            (kind == CaptureKind::kMasks ? it->second.masks : it->second.albedo).round.ticket == b.serial)
          EndRound(it->second, kind, nullptr);
      }
      if (b.what == Bulk::What::kPrefabs) {
        const auto it = groups_.find(b.fingerprint);
        if (it != groups_.end() && !it->second.prefabs_known) it->second.prefabs_requested = false;
      }
    }
    s.Reset();
  }
  work->Clear();
}

// ---------------------------------------------------------------------------------------------------------------
// Readbacks

void Manager::Impl::Process(uint32_t slot) {
  Slot& s = slots_[slot];
  // The queue fence covers every build and refit recorded in this slot.
  for (const Range& r : s.scratch) scratch_alloc_.FreeNow(r);
  s.scratch.clear();
  const uint8_t* bytes = readback_bytes_ + size_t{slot} * survey::kRecordStride;
  ++stats_.processed;
  survey::SurveyRecord record;
  bool record_ok = false;
  switch (s.purpose) {
    case Purpose::kSurvey:
      if (s.kind != PassKind::kNone) {
        record_ok = survey::Parse(bytes, static_cast<uint32_t>(s.requests.size()), &record) && record.kind == s.kind;
        if (record_ok) ProcessSurvey(s, record);
        else ++stats_.stale;
      }
      break;
    case Purpose::kCut:
      ProcessCut(slot, s, bytes);
      break;
    case Purpose::kBlas:
      ProcessBlas(s, bytes);
      break;
    case Purpose::kCheck:
      ProcessCheck(slot, s, bytes);
      break;
    case Purpose::kScene:
      if (s.table_region != kNoWord) free_table_regions_.push_back(s.table_region);
      // Only a completed build can make a region eligible for in-place updates.
      // A discarded recording never reaches this path. Keep the newest submission.
      if (s.pose_region < kSceneRegions) {
        auto& p = palm_[s.pose_region];
        if (s.submit_order >= p.completed_order) {
          p.completed_order = s.submit_order;
          p.completed_generation = s.pose_generation;
        }
        if (s.pose_refit) ++p.refits;
        else ++p.builds;
        if (!s.pose_refit || p.refits == 1 || p.refits % 60 == 0)
          decode_notes_.push_back("Wind completed region " + std::to_string(s.pose_region) + " generation " +
                                  std::to_string(s.pose_generation) + " builds " + std::to_string(p.builds) +
                                  " refits " + std::to_string(p.refits) + ".");
      }
      for (const Bulk& b : s.bulk) {
        if (b.what == Bulk::What::kMeshlets) {
          ReadMeshletRequests(s, b);
        } else if (b.what == Bulk::What::kEnvironment) {
          ReadEnvironment(s, b);
        } else if (b.what == Bulk::What::kSceneCopies && b.readback.bytes >= 4) {  // build 51: copies left out
          memcpy(&last_scene_copies_, bulk_bytes_ + b.readback.offset, 4);
          stats_.scene_copies += last_scene_copies_;
          ++stats_.scenes_counted;
        }
      }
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
      for (const uint64_t key : s.characters) {  // build 3 (5d): as the sections'
        const auto it = characters_.find(key);
        if (it != characters_.end() && it->second.build_slot == slot && it->second.build_use == s.use &&
            it->second.prior.bytes != 0) {
          blas_alloc_.Free(it->second.prior, frame_);
          it->second.prior = Range{};
        }
      }
      for (const Bulk& b : s.bulk) {
        if (b.what != Bulk::What::kDrawCounters) continue;
        // A geometry pass's counters each, then the instances' guard list (build 3 (7)).
        const uint32_t passes = static_cast<uint32_t>(s.bone_sections.size());
        const uint8_t* counters = bulk_bytes_ + b.readback.offset;
        for (uint32_t item = 0; item < passes && (item + 1) * draws::kCounterBytes <= b.readback.bytes; ++item) {
          uint32_t c[draws::kCounterBytes / 4];
          memcpy(c, counters + item * draws::kCounterBytes, draws::kCounterBytes);
          stats_.draw_inactive += c[2];
          stats_.draw_bones_out += c[3];
          ++stats_.draw_counters_read;
          // A character's: the rows its bones' view holds, for its section's next staging slot (0: its slot's list
          // had not run, nothing learned).
          if (s.bone_sections[item] != 0 && c[4] != 0) {
            uint32_t& rows = bone_rows_[s.bone_sections[item]];
            const uint32_t seen = std::min(c[4], draws::kMaxBoneRows);
            if (rows != seen) ++stats_.bone_rows_learned;
            rows = seen;
          }
          // How many of its cut-out clothes' triangles have no hole, if every one was looked at (not where its bones
          // were not there yet) and by the mask it still has.
          if (item < s.judged.size() && s.judged[item] != 0 && c[8] != 0) {
            const auto mask = draw_masks_.find(s.bone_sections[item]);
            const auto section = sections_.find(s.geometry_keys[item]);
            if (mask != draw_masks_.end() && mask->second.copied == s.judged[item] && section != sections_.end() &&
                section->second.triangles == c[8]) {
              mask->second.judged = s.judged[item];
              mask->second.whole = c[7];
              mask->second.of = c[8];
            }
          }
          // A cut-out prop built before the list that was to copy its UVs had run: copied and built again.
          if (c[6] != 0 && item < s.geometry_keys.size()) {
            ++stats_.prop_uvs_missed;
            const auto section = sections_.find(s.geometry_keys[item]);
            if (section != sections_.end()) section->second.uv_triangles = section->second.rebuild_after = 0;
          }
          // Triangles none of its mesh's (build 3 (7)), stored inactive: counted, and the section named.
          if (c[5] != 0) {
            (s.bone_sections[item] != 0 ? stats_.guarded_character_triangles : stats_.guarded_prop_triangles) += c[5];
            if (guard_notes_ < kGuardNotesPerWindow && item < s.geometry_keys.size()) {
              ++guard_notes_;
              const auto section = sections_.find(s.geometry_keys[item]);
              char line[320];
              snprintf(line, sizeof(line),
                       "Guard: %u of the %u triangles of a %s's section (%016llx) were none of its mesh's (skinned "
                       "far from their bind pose, or past any size) and were left out; recorded %s, our frame %llu.",
                       c[5], section != sections_.end() ? section->second.triangles : 0u,
                       s.bone_sections[item] != 0 ? "character" : "prop",
                       static_cast<unsigned long long>(s.geometry_keys[item]), PathName(s.draw_path),
                       static_cast<unsigned long long>(s.frame));
              Note(line);
            }
          }
        }
        if (uint64_t{passes} * draws::kCounterBytes + draws::kGuardBytes <= b.readback.bytes) {
          uint32_t guard[draws::kGuardBytes / 4];
          memcpy(guard, counters + passes * draws::kCounterBytes, draws::kGuardBytes);
          stats_.guarded_instances += guard[0];
          for (uint32_t i = 0; i < std::min(guard[0], draws::kGuardEntries) && guard_notes_ < kGuardNotesPerWindow;
               ++i) {
            ++guard_notes_;
            Note("Guard: an instance with a transform far from a rigid one was placed nowhere: " +
                 (guard[1 + i] < ring_info_.size() ? DescribeRing(ring_info_[guard[1 + i]])
                                                   : std::string("(ring index out of range)")) +
                 ".");
          }
        }
      }
      break;
  }
  FinishMeshletList(s, true);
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
    if (s.timing_kinds[i] == kSunPass) SunPassTimed(double(t[1] - t[0]) * 1000.0 / double(frequency), s.frame);
  }
}

void Manager::Impl::ProcessBulk(Slot& s, const survey::SurveyRecord* record) {
  for (const Bulk& b : s.bulk) {
    const auto it = groups_.find(b.fingerprint);
    if (b.what == Bulk::What::kTriangles && it != groups_.end() && record != nullptr) {
      Group& g = it->second;
      Generation& n = g.next;
      // From a record whose size request ran in this list or before it (status 1 or 3).
      for (size_t i = 0; i < s.requests.size(); ++i) {
        if (s.requests[i].first != b.fingerprint || (record->request_status[i] != 1 && record->request_status[i] != 3))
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
    } else if ((b.what == Bulk::What::kMaskList || b.what == Bulk::What::kAlbedoList) && it != groups_.end()) {
      const CaptureKind kind = b.what == Bulk::What::kMaskList ? CaptureKind::kMasks : CaptureKind::kAlbedo;
      if ((kind == CaptureKind::kMasks ? it->second.masks : it->second.albedo).round.ticket == b.serial)
        EndRound(it->second, kind, bulk_bytes_ + b.readback.offset);
    } else if (b.what == Bulk::What::kPrefabs && it != groups_.end()) {
      Group& g = it->second;
      if (g.copies[kC][1].offset == b.source_offset && !g.prefabs_known) {
        const uint32_t n = b.readback.bytes / 144;
        g.prefabs.resize(n);
        g.spheres.resize(n);
        g.lod_prefabs = false;
        for (uint32_t p = 0; p < n; ++p) {
          int32_t first_last[2];
          memcpy(first_last, bulk_bytes_ + b.readback.offset + size_t{p} * 144, 8);
          uint32_t flags = 0;
          memcpy(&flags, bulk_bytes_ + b.readback.offset + size_t{p} * 144 + 12, 4);
          g.lod_prefabs |= (flags & kLodHierarchyFlag) != 0;
          memcpy(g.spheres[p].data(), bulk_bytes_ + b.readback.offset + size_t{p} * 144 + 96, 16);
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

// ---------------------------------------------------------------------------------------------------------------
// The present and the log

// Requests waiting less than stuck_frames get every dispatch of their kind; older ones (their group out of view) only
// the surveys of every dispatch.
void Manager::Impl::UpdateWants() {
  // Stop *new* recording requests, not the callbacks for lists already open
  // or the processing of their readbacks and fences. Checks can finish and
  // a deliberate depth check still works without the lighting passes.
  if (settings_.pause_when_off && !scene_on_ && !check_wanted_ && !pending_check_.sampled) {
    for (auto& want : wants_) want = false;
    draws_wanted_ = noncasters_wanted_ = false;
    check_first_frame_ = kNoWord;
    base_surveys_ = false;
    decode_batches_.Clear();
    watch_count_ = 0;
    surveys_paused_ = true;
    return;
  }
  // The periodic surveys of the passes, spread over the period's frames so that none of them is long. The culling and
  // the base pass's come together: a decode asks that both have found its group (Advance).
  const bool all_passes = surveys_paused_;
  const auto due = [&](uint32_t turn) {
    return settings_.survey_every != 0 && (all_passes || (frame_ + turn) % settings_.survey_every == 0);
  };
  const bool found_now = due(0), materials_now = due(1);
  surveys_paused_ = false;
  const auto fresh = [&](uint64_t since) { return frame_ - since < settings_.stuck_frames; };
  bool chains[kPassKinds] = {}, decodes = false, close = false, shadow_now = false;
  watch_count_ = 0;
  decode_batches_.Clear();
  for (auto& [fp, g] : groups_) {
    // (The periodic surveys carry every copy's request. Those of a pass that has not drawn the group lately wait for
    // them: forty surveys a frame for groups out of view cost half a millisecond in Costa del Sol's harbour.)
    for (int k = 1; k < kB; ++k)
      chains[k] |= g.copy[k].active && !g.copy[k].done && fresh(g.copy[k].planned) && Found(g, k);
    const Generation& n = g.next;
    const bool size = n.stage == Stage::kSize && n.size.mode == 1;
    const bool decode = n.stage == Stage::kDecode && n.decode.mode == 2;
    if (size || decode) {
      const uint64_t age = g.ShadowAge(frame_);
      const bool base = Found(g, kB);
      // The first build waits for a base pass. A rebuild already has a
      // working shadow-only source and can use it straight away. Never
      // discard texture coordinates in favour of the faster path.
      const bool shadow_only = !base && g.active.stage == Stage::kComplete;
      const bool shadow = Found(g, kS) && (shadow_only || age >= kShadowAfterFrames);
      const bool texture = !shadow_only || !g.active.uv_less ||
                           DecodeBatches::Recent(frame_, g.uv_seen, settings_.survey_every, kSurveyReadFrames);
      decode_batches_.Offer({fp, size ? n.size.ticket : n.decode.ticket}, base, shadow,
                            decode && texture && age < settings_.stuck_frames);
      decodes |= base && fresh(n.since);
      shadow_now |= shadow && frame_ - n.since < 2 * uint64_t{settings_.stuck_frames};
    }
    // Work for a base pass list's close: a cut, a prefab read or BLAS builds.
    close |= (CopiesDone(g) && n.stage == Stage::kCopying) || (g.copy[kC].done && !g.prefabs_requested) ||
             (n.stage == Stage::kBuild && n.planned && n.unrecorded != 0) || g.active.to_compact != 0 ||
             n.to_compact != 0;
  }
  wants_[kC] = found_now || chains[kC];
  wants_[kL] = due(3) || chains[kL];
  wants_[kM] = due(2) || chains[kM];
  // Build 61: while a group never drawn where ours fit is named nearer than the game's depth (NoteFit's watch), the
  // base pass every frame, so that a group it draws is known within frames and one it does not leaves.
  base_surveys_ = found_now || decodes || frame_ <= watch_until_;
  // Masks and albedo: rounds due for a group a survey of their pass found lately (planned at the close), or the
  // survey of every dispatch (which finds the groups).
  bool masks_due = false, albedo_due = false;
  for (auto& [fp, g] : groups_) {
    masks_due |= RoundDue(g.masks);
    albedo_due |= RoundDue(g.albedo);
  }
  masked_surveys_ = albedo_surveys_ = materials_now;
  wants_[Index(PassKind::kMasked)] = materials_now || masks_due;
  wants_[Index(PassKind::kAlbedo)] = materials_now || albedo_due;
  // Every frame's draws for the scene (else only while a check is wanted or sampled: from its request until it is
  // traced, so that every list of its frame records them), and every frame's base pass close for its environment
  // instances. A check's frames also take the sections that cast nothing in the game (its depth sees them, the sun's
  // rays do not), and it samples a frame whose every list closed after the request (check_first_frame_).
  const bool scene = settings_.frame_scene && scene_on_;
  const bool checking = check_wanted_ || pending_check_.sampled;
  draws_wanted_ = scene || checking;
  if (checking && !noncasters_wanted_) ++check_serial_;  // a check's period begins
  noncasters_wanted_ = checking;
  if (!checking) check_first_frame_ = kNoWord;
  else if (check_first_frame_ == kNoWord && view_frame_known_) check_first_frame_ = newest_view_frame_ + 2;
  wants_[kB] = scene || base_surveys_ || close || (check_wanted_ && !check_recorded_);
  wants_[kS] = due(4) || shadow_now;
  // Every decode offered by RecordKept must have its ticket invalidated
  // if the game streams out what its cut takes, even between periodic surveys. Build the union
  // after applying all three limits, before the first list can record.
  decode_batches_.Select(frame_);
  const auto watch = [&](uint64_t fp, const Group& g, uint32_t status_word, uint32_t ticket) {
    watches_[watch_count_++] = {fp, g.copies[kC][3].offset, g.counts[kC][3], status_word, ticket};
  };
  for (int source = 0; source < DecodeBatches::kCount; ++source) {
    if (source == DecodeBatches::kBase ? !base_surveys_ : !wants_[kS]) continue;
    for (auto [fp, ticket] : decode_batches_.batch[source]) {
      Group& g = groups_.at(fp);
      Generation& n = g.next;
      if (n.stage != Stage::kDecode || n.guarded_frame == frame_) continue;
      watch(fp, g, n.decode.status_word, ticket);
      n.guarded_frame = frame_;
    }
  }
  if (watch_count_) wants_[kC] = true;
  // The other generations cut are watched by the surveys that come anyway: one whose cut is lost starts again at once.
  for (const auto& [fp, g] : groups_) {
    const Generation& n = g.next;
    if (n.guarded_frame == frame_ || (n.stage != Stage::kCut && n.stage != Stage::kSize && n.stage != Stage::kDecode))
      continue;
    if (watch_count_ == internal::kMaxWatches) break;
    watch(fp, g, survey::ResidencyWatch::kNoDecode, 0);
  }
}

void Manager::Impl::AtPresent(const float* to_sun) {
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
      if (SceneReady(sc, pc.queue)) region = r;
      else coming = true;
    }
    const bool past = pc.view_key == 0 || !(settings_.frame_scene && scene_on_) ||
                      (view_frame_known_ && pc.view_frame != kNoWord &&
                       static_cast<int32_t>(newest_view_frame_ - pc.view_frame) > 0) ||
                      (pc.queue != nullptr && frame_ - pc.submitted_frame >= kCheckOwnScenePresents);
    if (pc.queue != nullptr && (region != kSceneRegions || (past && !coming))) {
      RecordCheckList(pc.queue, region, to_sun);
    } else if (frame_ - pc.sampled_frame > kCheckWaitFrames) {
      ++stats_.checks_no_scene;
      pending_check_ = PendingCheck{};
      check_recorded_ = false;
    }
  }
  // Build 3 (5b): the kept draws of views no scene took (no sun's draw came for them), in a batch of ours; and what is
  // too old to be taken any more.
  RecordPresentBatches();
  for (auto k = kept_.begin(); k != kept_.end();) {
    if (frame_ - k->kept < kDrawBlockPresents) {
      ++k;
      continue;
    }
    stats_.draws_kept_dropped += k->draws.size();
    RecycleKept(*k);
    k = kept_.erase(k);
  }
  std::erase_if(kept_lists_, [&](const auto& kl) { return frame_ - kl.second.kept >= 2 * kDrawBlockPresents; });
  if (draws_wanted_) ++draw_frames_;
  ++frame_;
  most_builds_ = std::max(most_builds_, builds_this_frame_);
  builds_this_frame_ = 0;
  uv_bytes_this_frame_ = 0;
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
  // If a fence advances halfway through the scan, a later slot could otherwise report "already done"
  // a present before the slot with the actual decode counters, even when both have the same fence value.
  for (auto& [queue, q] : queues_)
    if (q.fence != nullptr) q.completed = q.fence->GetCompletedValue();
  Retirement retirement{frame_, {}};
  ready_slots_.clear();
  for (uint32_t i = 0; i < kSlots; ++i) {
    Slot& s = slots_[i];
    if (s.state == SlotState::kFree) continue;
    if (s.state == SlotState::kInFlight) {
      const auto q = queues_.find(s.queue);
      if (q != queues_.end() && q->second.completed >= s.fence_value) {
        ready_slots_.push_back(i);
        continue;
      }
    }
    // A timeout cannot cancel a recorded list. Its upload slot, status words and destinations must
    // survive until reset/destruction or fence completion, even if another list finished its requests.
    const uint64_t age = frame_ - s.frame;
    if (age == kQuarantineFrames) ++stats_.late_slots;
    if (age >= kQuarantineFrames) retirement.pending.push_back(s.frame);
  }
  std::sort(retirement.pending.begin(), retirement.pending.end());
  // Read in the order their lists were submitted, the order the GPU ran them in (build 3 (7c): a decode's counters
  // come from the dispatch that ran it, read before those that found it done); of a list's a scene's before a check's,
  // which names what the scene holds.
  const auto order = [&](uint32_t slot) {
    return std::pair(slots_[slot].submit_order, slots_[slot].purpose != Purpose::kScene);
  };
  std::sort(ready_slots_.begin(), ready_slots_.end(), [&](uint32_t a, uint32_t b) { return order(a) < order(b); });
  for (const uint32_t i : ready_slots_) {
    Process(i);
    slots_[i].state = SlotState::kFree;
  }
  for (Allocator* a : {&copies_alloc_, &work_alloc_, &soup_alloc_, &blas_alloc_, &scratch_alloc_, &bulk_alloc_,
                       &mask_alloc_, &albedo_alloc_, &section_alloc_, &records_alloc_})
    a->Tick(retirement);
  copy_words_.Tick(retirement);
  work_words_.Tick(retirement);
  DropReplaced();
  for (auto& [fp, g] : groups_) Advance(g);
  PlanRebuilds();
  if (++presents_since_sweep_ >= kSectionSweepPresents) {
    presents_since_sweep_ = 0;
    DropSections();
  }
  UpdateWants();
}

std::vector<std::string> Manager::Impl::Report() {
  std::lock_guard lock(mutex_);
  std::vector<std::string> lines;
  uint32_t complete = 0, building = 0, rebuilding = 0, waiting = 0, uv_less = 0, finer_kept = 0;
  uint64_t triangles = 0, blas_bytes = 0;
  for (auto& [fp, g] : groups_) {
    const bool in_use = g.active.stage == Stage::kComplete, built = g.next.stage != Stage::kNone;
    complete += in_use;
    uv_less += in_use && g.active.uv_less;
    building += built;
    rebuilding += in_use && built;
    waiting += in_use && !built && (g.mips_hash != g.cuts.considered || g.redo_copy);
    finer_kept += in_use && g.coarser_frame != 0;
    if (in_use)
      for (const uint32_t t : g.active.triangles) triangles += t;
    for (const Range& r : g.active.blas) blas_bytes += r.bytes;
    for (const Range& r : g.next.blas) blas_bytes += r.bytes;
  }
  const Stats& n = stats_;
  const Stats& o = reported_;
  const auto d = [](uint64_t a, uint64_t b) { return static_cast<unsigned long long>(a - b); };
  char line[1500], refused[80] = "";
  if (n.no_room != o.no_room)
    snprintf(refused, sizeof(refused), " (the last: %.1f MB of %s)", refused_bytes_ / 1048576.0, refused_);
  snprintf(line, sizeof(line),
           "Capture: %zu groups (%llu new, %llu dropped; kept out of their slots %u, dropped from them unseen too "
           "long %llu, for room %llu), %u in use, %u building (%u of them rebuilds); %.2f M "
           "triangles in use, BLASes %.0f MB; in use: copies %.1f of %u MB, work %.1f of %u MB, soup %.0f of %u MB, "
           "BLAS memory %.0f of %llu MB, status words %u; UV-less in use %u. This window: surveys culling %llu, LOD "
           "%llu, meshlet %llu, base %llu, shadow mesh %llu (decodes there %llu); rebuilt for their UVs %llu; copy "
           "requests %llu, done %llu "
           "(sizes differ %llu, out of range %llu, no room %llu%s, no status "
           "word %llu, arrays changed %llu); cuts %llu of %llu recorded, sizes %llu, decodes %llu, BLAS builds %llu "
           "(%.2f M triangles, most in a frame %u), compacted %llu (%.1f to %.1f MB), groups in several pieces of the "
           "soup %llu, checks %llu (skipped, depth "
           "touched: %llu); records read %llu "
           "(stale %llu, no free slot %llu, pending after %u presents %llu).",
           groups_.size(), d(n.groups_new, o.groups_new), d(n.groups_dropped, o.groups_dropped), kept_groups_,
           d(n.kept_dropped_age, o.kept_dropped_age), d(n.kept_dropped_room, o.kept_dropped_room), complete, building,
           rebuilding, triangles / 1e6, blas_bytes / 1048576.0, copies_alloc_.in_use() / 1048576.0, copies_bytes_ >> 20,
           work_alloc_.in_use() / 1048576.0, work_bytes_ >> 20,
           (soup_triangles_ - soup_alloc_.free_bytes()) * 36.0 / 1048576.0, (soup_triangles_ * 36u) >> 20,
           (blas_bytes_ - blas_alloc_.free_bytes()) / 1048576.0, static_cast<unsigned long long>(blas_bytes_ >> 20),
           copy_words_.in_use() + work_words_.in_use(), uv_less, d(n.surveys[kC], o.surveys[kC]),
           d(n.surveys[kL], o.surveys[kL]), d(n.surveys[kM], o.surveys[kM]), d(n.surveys[kB], o.surveys[kB]),
           d(n.surveys[kS], o.surveys[kS]), d(n.shadow_decodes, o.shadow_decodes), d(n.uv_rebuilds, o.uv_rebuilds),
           d(n.requests_sent, o.requests_sent), d(n.copies_done, o.copies_done), d(n.sizes_differ, o.sizes_differ),
           d(n.out_of_range, o.out_of_range), d(n.no_room, o.no_room), refused, d(n.no_status, o.no_status),
           d(n.arrays_changed, o.arrays_changed), d(n.cuts_done, o.cuts_done), d(n.cuts_recorded, o.cuts_recorded),
           d(n.sizes_done, o.sizes_done), d(n.decodes_done, o.decodes_done), d(n.blas_built, o.blas_built),
           (n.blas_triangles - o.blas_triangles) / 1e6, most_builds_, d(n.blas_compacted, o.blas_compacted),
           (n.compacted_from - o.compacted_from) / 1048576.0, (n.compacted_to - o.compacted_to) / 1048576.0,
           d(n.soup_shared_out, o.soup_shared_out), d(n.checks, o.checks),
           d(n.check_skipped_touched, o.check_skipped_touched), d(n.processed, o.processed), d(n.stale, o.stale),
           d(n.no_slot, o.no_slot), kQuarantineFrames, d(n.late_slots, o.late_slots));
  lines.push_back(line);
  {  // Build 61 (NoteFit)
    uint32_t absent = 0, fit_drawn = 0;
    for (const auto& [fp, g] : groups_) {
      absent += g.absent;
      fit_drawn += g.fit_drawn;
    }
    snprintf(line, sizeof(line),
             "Groups the game draws no more: out of our scene now %u (this window left %llu, %llu of them at the "
             "game's %llu camera cuts, back %llu; left out of "
             "scenes %llu, per scene and group); drawn where ours fit %u of %zu; fit judgements read %llu, "
             "environment instances they named %llu; the base pass watched (surveyed every frame) %s.",
             absent, d(n.groups_absent, o.groups_absent), d(n.groups_cut, o.groups_cut),
             d(n.camera_cuts, o.camera_cuts), d(n.groups_back, o.groups_back),
             d(n.scene_groups_absent, o.scene_groups_absent), fit_drawn, groups_.size(), d(n.fit_read, o.fit_read),
             d(n.fit_names, o.fit_names), frame_ <= watch_until_ ? "now" : "not now");
    lines.push_back(line);
  }
  // Generations in one stage longer than stuck_frames, by what they wait for (session 30: 7 groups building for
  // minutes): copies at a chain pass (and of them, groups that pass never found), the base pass (cut, size, decode),
  // BLAS builds; the first such group in detail.
  uint32_t stuck = 0, copy_waits[3] = {}, never_seen[3] = {}, base_waits = 0, build_waits = 0;
  const Group* first_stuck = nullptr;
  for (const auto& [fp, g] : groups_) {
    const Generation& gen = g.next;
    if (gen.stage == Stage::kNone || frame_ - gen.since < settings_.stuck_frames) continue;
    ++stuck;
    if (first_stuck == nullptr) first_stuck = &g;
    if (gen.stage == Stage::kCopying) {
      for (const int k : {kC, kL, kM}) {
        const bool wanted = !g.copy[k].done && (k != kL || !g.prefabs_known || g.lod_prefabs);
        copy_waits[k - kC] += wanted;
        never_seen[k - kC] += wanted && g.found_frame[k] == 0;
      }
    } else if (gen.stage == Stage::kBuild) {
      ++build_waits;
    } else {
      ++base_waits;
    }
  }
  if (first_stuck != nullptr) {
    static constexpr const char* kStageNames[] = {"none",     "copying",         "cutting", "sizing",
                                                  "decoding", "building BLASes", "complete"};
    const Group& g = *first_stuck;
    // Per pass, how long ago it last found the group: a copy waits for its own pass (session 34: a rebuild waited at
    // the culling pass while the shadow mesh passes alone found the group, out of the main view).
    std::string ago[5];
    const int kinds[5] = {kC, kL, kM, kB, kS};
    for (int i = 0; i < 5; ++i)
      ago[i] = g.found_frame[kinds[i]] == 0 ? "-" : std::to_string(frame_ - g.found_frame[kinds[i]]);
    snprintf(line, sizeof(line),
             "Groups in one stage longer than %u frames: %u, waiting for copies %u (at the culling pass %u, of them "
             "never found there %u; LOD %u, never found %u; meshlet %u, never found %u), for the base pass (cut, size "
             "or decode) %u, for BLAS builds %u. The first: group %016llx %s for %llu frames (a %s), last found by the "
             "culling, LOD, meshlet, base and shadow mesh passes %s %s %s %s %s frames ago (- never).",
             settings_.stuck_frames, stuck, stuck - base_waits - build_waits, copy_waits[0], never_seen[0],
             copy_waits[1], never_seen[1], copy_waits[2], never_seen[2], base_waits, build_waits,
             static_cast<unsigned long long>(g.fingerprint), kStageNames[static_cast<int>(g.next.stage)],
             static_cast<unsigned long long>(frame_ - g.next.since),
             g.active.stage == Stage::kComplete ? "rebuild" : "first build", ago[0].c_str(), ago[1].c_str(),
             ago[2].c_str(), ago[3].c_str(), ago[4].c_str());
    lines.push_back(line);
  }
  // The capture's work runs in many frames: per frame on average. The check's runs once a window: per check.
  // Frames here are presents, those that show a new frame of the game's (frame_clock.hpp).
  const uint64_t frames = std::max<uint64_t>(frame_ - reported_frame_, 1);
  double cpu_us[kCpuKinds];
  for (int k = 0; k < kCpuKinds; ++k) cpu_us[k] = (n.cpu_ns[k] - o.cpu_ns[k]) / 1e3 / frames;
  const uint64_t checks = d(n.checks, o.checks), own_scenes = d(n.checks_own_scene, o.checks_own_scene);
  double gpu_ms[kTimingKinds], gpu_total = 0;
  for (int k = 0; k < kTimingKinds; ++k) {
    const double ms = (n.gpu_ns[k] - o.gpu_ns[k]) / 1e6;
    gpu_total += ms / frames;
    gpu_ms[k] = k == kCheck  ? ms / std::max<uint64_t>(checks, 1)
                : k == kTlas ? ms / std::max<uint64_t>(own_scenes, 1)
                             : ms / frames;
  }
  // The whole frame: the window's wall clock over its presents (none the first window).
  const auto now = std::chrono::steady_clock::now();
  const double window_ms = reported_time_.time_since_epoch().count() == 0
                               ? 0.0
                               : std::chrono::duration<double, std::milli>(now - reported_time_).count();
  reported_time_ = now;
  if (window_ms > 0 && frame_ > reported_frame_) {
    snprintf(line, sizeof(line), "The frame: %.3f ms a present, %.1f presents a second (%llu in %.1f s).",
             window_ms / frames, 1000.0 * frames / window_ms, static_cast<unsigned long long>(frame_ - reported_frame_),
             window_ms / 1000.0);
    lines.push_back(line);
  }
  snprintf(
      line, sizeof(line),
      "GPU time of our work: %.3f ms a present (surveys at the culling chains %.3f, base pass surveys and decodes "
      "%.3f, cuts %.3f, BLAS builds %.3f, characters and props %.3f, scenes at the light draws %.3f, the pixels' "
      "marks %.3f, the sun's pass %.3f, the AO's %.3f, local shadows %.3f, our ambient light's %.3f: its sky %.3f, "
      "rays %.3f, reuse "
      "%.3f, the probes' blend %.3f, their light at the pixels %.3f (the characters' and detail pixels' own %.3f, "
      "the bounce cache's %.3f); our reflections' %.3f: at SampleGI %.3f, at "
      "the composite %.3f; direct light %.3f); per check (%llu this window): depth sample and rays %.3f ms against %u "
      "instances, a scene of its own %.3f ms (%llu checks built one); %llu blocks timed. CPU under the capture's "
      "lock, us a present: "
      "list closes %.1f, light draws %.1f, submissions %.1f, presents %.1f; of them the characters' and props' "
      "sections %.1f (in their batches at the light draws and presents, or in lists processed in themselves).",
      gpu_total, gpu_ms[kChainSurveys], gpu_ms[kBaseSurveys], gpu_ms[kCuts], gpu_ms[kBlasBuilds], gpu_ms[kDraws],
      gpu_ms[kScene], gpu_ms[kMarksPass], gpu_ms[kSunPass], gpu_ms[kAoPass], gpu_ms[kLocalPass],
      gpu_ms[kGiSky] + gpu_ms[kGiRays] + gpu_ms[kGiReuse] + gpu_ms[kGiBlend] + gpu_ms[kGiSample] + gpu_ms[kGiExtra] +
          gpu_ms[kGiCache],
      gpu_ms[kGiSky], gpu_ms[kGiRays], gpu_ms[kGiReuse], gpu_ms[kGiBlend],
      gpu_ms[kGiSample] + gpu_ms[kGiExtra] + gpu_ms[kGiCache], gpu_ms[kGiExtra], gpu_ms[kGiCache],
      gpu_ms[kReflectRays] + gpu_ms[kReflectResolve], gpu_ms[kReflectRays], gpu_ms[kReflectResolve],
      gpu_ms[kDirectLight], checks, gpu_ms[kCheck], last_check_instances_, gpu_ms[kTlas],
      static_cast<unsigned long long>(own_scenes), d(n.gpu_blocks, o.gpu_blocks), cpu_us[kCpuClose], cpu_us[kCpuLight],
      cpu_us[kCpuSubmit], cpu_us[kCpuPresent], cpu_us[kCpuDraws]);
  lines.push_back(line);
  snprintf(line, sizeof(line),
           "Streaming this window: first builds %llu; rebuilds started %llu, done %llu, nothing to rebuild %llu, "
           "left as only coarser %llu (taken later %llu); meshes cut finer %llu, coarser %llu (triangle counts "
           "changed with the same cut: %llu); prefabs rebuilt %llu, kept %llu. Now %u groups with changed mips wait "
           "for a rebuild, %u hold a finer cut than the game's mips give. Characters and props: %llu "
           "sections drawn, %.2f M triangles (no room %llu; triangles out of range %llu, bone rows out of range %llu); "
           "masked %llu (parted into whole and torn triangles %llu, solid as their masks have no hole there %llu; "
           "by their strands too %llu; masks copied %llu, given back %llu, left opaque for want of room "
           "%llu; cut-out props' UVs "
           "copied %llu, not there in time %llu; cut out by the mask of another draw of theirs %llu, left out as built "
           "otherwise in their batch %llu; of a mesh drawn solid too %llu; met from their front alone %llu).",
           d(n.first_builds, o.first_builds), d(n.rebuilds, o.rebuilds), d(n.rebuilds_done, o.rebuilds_done),
           d(n.rebuilds_unchanged, o.rebuilds_unchanged), d(n.rebuilds_held, o.rebuilds_held),
           d(n.coarsenings, o.coarsenings), d(n.meshes_finer, o.meshes_finer), d(n.meshes_coarser, o.meshes_coarser),
           d(n.meshes_unexpected, o.meshes_unexpected), d(n.prefabs_rebuilt, o.prefabs_rebuilt),
           d(n.prefabs_reused, o.prefabs_reused), waiting, finer_kept, d(n.draws, o.draws),
           (n.draw_triangles - o.draw_triangles) / 1e6, d(n.draws_no_room, o.draws_no_room),
           d(n.draw_inactive, o.draw_inactive), d(n.draw_bones_out, o.draw_bones_out),
           d(n.draws_masked, o.draws_masked), d(n.draws_split, o.draws_split), d(n.draws_whole, o.draws_whole),
           d(n.draws_with_strands, o.draws_with_strands), d(n.draw_masks_copied, o.draw_masks_copied),
           d(n.draw_masks_dropped, o.draw_masks_dropped), d(n.draw_masks_no_room, o.draw_masks_no_room),
           d(n.prop_uvs_staged, o.prop_uvs_staged), d(n.prop_uvs_missed, o.prop_uvs_missed),
           d(n.draws_mask_lent, o.draws_mask_lent), d(n.sections_at_odds, o.sections_at_odds),
           d(n.draws_layers, o.draws_layers), d(n.draws_one_sided, o.draws_one_sided));
  lines.push_back(line);
  if (n.same_revisited != o.same_revisited || n.coarser_revisited != o.coarser_revisited) {
    snprintf(line, sizeof(line), "Streaming revisits this window: same cut %llu, coarser %llu.",
             d(n.same_revisited, o.same_revisited), d(n.coarser_revisited, o.coarser_revisited));
    lines.push_back(line);
  }
  if (n.meshlet_draws != o.meshlet_draws || n.meshlet_frames != o.meshlet_frames) {
    snprintf(line, sizeof(line),
             "Opaque LocalVF meshlets this window: %llu sections, %llu list decodes, %llu skipped, "
             "%llu visible triangles, %llu views over capacity. Skipped for mixed views %llu, "
             "allocation %llu.",
             d(n.meshlet_draws, o.meshlet_draws), d(n.meshlet_lists, o.meshlet_lists),
             d(n.meshlet_skipped, o.meshlet_skipped), d(n.meshlet_triangles, o.meshlet_triangles),
             d(n.meshlet_overflows, o.meshlet_overflows), d(n.meshlet_mixed, o.meshlet_mixed),
             d(n.meshlet_space, o.meshlet_space));
    lines.push_back(line);
    snprintf(line, sizeof(line),
             "LocalVF cache this window: %llu views, %llu placed, %llu copies, %llu misses, "
             "%llu built, %llu deferred, %llu invalid, %llu evicted, %.2f MB resident.",
             d(n.meshlet_frames, o.meshlet_frames), d(n.meshlet_placed, o.meshlet_placed),
             d(n.meshlet_copies, o.meshlet_copies), d(n.meshlet_misses, o.meshlet_misses),
             d(n.meshlet_builds, o.meshlet_builds), d(n.meshlet_deferred, o.meshlet_deferred),
             d(n.meshlet_bad, o.meshlet_bad), d(n.meshlet_evicted, o.meshlet_evicted), mesh_bytes_ / 1048576.0);
    lines.push_back(line);
  }
  {
    uint64_t section_triangles = 0, section_blas = 0;
    for (const auto& [key, sec] : sections_) {
      section_triangles += sec.triangles;
      section_blas += sec.blas.bytes;
    }
    size_t bodies = 0;
    for (const auto& [key, c] : characters_) section_blas += c.blas.bytes, bodies += c.body;  // build 3 (5d)
    // The newest scene whose characters and props are chosen (its list submitted).
    const Scene* filled = nullptr;
    for (const Scene& sc : scenes_)
      if (sc.filled && (filled == nullptr || sc.built > filled->built)) filled = &sc;
    const Scene last = filled != nullptr ? *filled : Scene{};
    snprintf(
        line, sizeof(line),
        "Characters and props kept: sections built %llu, refit %llu, kept %llu, waiting for the build budget %llu, "
        "waiting for an unsubmitted list that builds them %llu (with the BLAS before %llu), dropped %llu; %zu kept "
        "now (%.2f M triangles, "
        "BLASes %.0f MB; characters in a BLAS each %zu, %zu of them people or creatures, built %llu, refit %llu, "
        "dropped %llu); draws of another "
        "view than their list's %llu; draws of the shadow passes %llu, of a "
        "character already taken in its frame %llu, of non-casters with no check wanted %llu. Scenes: "
        "environment instances written "
        "%llu, TLASes built %llu (the last: %u environment and %u character and prop instances), with more "
        "character and prop instances than their %u slots %llu; instances left out as copies of one placed before "
        "them in their scene (build 51) %llu in %llu scenes read back, the last %u; with no base "
        "pass $Globals yet %llu, without the environment because the game drew none lately %llu, with its origin "
        "from the game's own buffer %llu, no free table region %llu; character and prop lists submitted after their "
        "view's scene %llu. Checks against the sun's scene %llu, against their own %llu, dropped %llu.",
        d(n.sections_built, o.sections_built), d(n.sections_refit, o.sections_refit),
        d(n.sections_kept, o.sections_kept), d(n.sections_waiting, o.sections_waiting),
        d(n.sections_pending, o.sections_pending), d(n.sections_prior, o.sections_prior),
        d(n.sections_dropped, o.sections_dropped), sections_.size(), section_triangles / 1e6, section_blas / 1048576.0,
        characters_.size(), bodies, d(n.characters_built, o.characters_built),
        d(n.characters_refit, o.characters_refit), d(n.characters_dropped, o.characters_dropped),
        d(n.draws_other_view, o.draws_other_view), d(n.draws_shadow, o.draws_shadow),
        d(n.draws_repeated, o.draws_repeated), d(n.draws_noncasting_left_out, o.draws_noncasting_left_out),
        d(n.scene_environments, o.scene_environments), d(n.scene_tlases, o.scene_tlases), last.environment, last.draws,
        kSceneDrawSlots, d(n.scene_draws_over, o.scene_draws_over), d(n.scene_copies, o.scene_copies),
        d(n.scenes_counted, o.scenes_counted), last_scene_copies_, d(n.scene_no_globals, o.scene_no_globals),
        d(n.scene_environment_undrawn, o.scene_environment_undrawn), d(n.scene_origin_unread, o.scene_origin_unread),
        d(n.scene_no_tables, o.scene_no_tables), d(n.late_draw_lists, o.late_draw_lists),
        d(n.checks_sun_scene, o.checks_sun_scene), d(n.checks_own_scene, o.checks_own_scene),
        d(n.checks_no_scene, o.checks_no_scene));
    lines.push_back(line);
    const EnvironmentRead& e = environment_reads_[environment_read_];
    snprintf(
        line, sizeof(line),
        "The environment in the scenes: the last read back held %u of the %u control points large enough on screen "
        "for the game to draw (of %u in %u groups), in room for %u of at most %u. The most the least size was "
        "raised this window for want of room %.1f times; groups left out for want of room in the table %llu.",
        e.placed, e.wanted, e.points, e.groups, e.room, settings_.max_instances,
        std::exp2(0.5 * (std::max(environment_step_, 1u) - 1)), d(n.scene_groups_left_out, o.scene_groups_left_out));
    lines.push_back(line);
    environment_step_ = 0;
    snprintf(line, sizeof(line),
             "Batches: character and prop draws kept for their view's batch %llu; batches at a sun's draw %llu, at a "
             "present %llu, for a check's own scene %llu; lists processed in themselves %llu; kept draws dropped %llu. "
             "Lists whose own draws before their light draw were staged and batched there %llu (draws left for the "
             "close, their descriptors in another heap %llu). "
             "Staged at the closes: %llu draws, %.1f MB; draws left out unstaged %llu; bone rows learned %llu times, "
             "known for %zu sections. Batches left out for want of room: %llu; their builds took turns in the "
             "scratch %llu times.",
             d(n.draws_kept, o.draws_kept), d(n.batches_sun, o.batches_sun), d(n.batches_present, o.batches_present),
             d(n.batches_check, o.batches_check), d(n.draw_lists_in_place, o.draw_lists_in_place),
             d(n.draws_kept_dropped, o.draws_kept_dropped), d(n.draw_lists_at_light, o.draw_lists_at_light),
             d(n.draws_other_heap, o.draws_other_heap), d(n.draws_staged, o.draws_staged),
             (n.stage_bytes - o.stage_bytes) / 1048576.0, d(n.draws_unstaged, o.draws_unstaged),
             d(n.bone_rows_learned, o.bone_rows_learned), bone_rows_.size(), d(n.batches_refused, o.batches_refused),
             d(n.scratch_turns, o.scratch_turns));
    lines.push_back(line);
    snprintf(line, sizeof(line),
             "Guards (build 3 (7)): triangles none of their mesh's, left out: characters' %llu, props' %llu; "
             "instances with a transform far from a rigid one, placed nowhere: %llu; the environment's control points "
             "no rigid placement, placed nowhere: %llu; checks that named the instances behind ours nearer: %llu.",
             d(n.guarded_character_triangles, o.guarded_character_triangles),
             d(n.guarded_prop_triangles, o.guarded_prop_triangles), d(n.guarded_instances, o.guarded_instances),
             d(n.guarded_control_points, o.guarded_control_points), d(n.checks_named, o.checks_named));
    lines.push_back(line);
  }
  {
    snprintf(line, sizeof(line),
             "Stale decodes (build 3 (7c)): dropped %llu (%llu triangles of meshlets not what their cut and sizes "
             "saw; entries sized past one meshlet, left unwritten, %llu); decodes taken as done without their "
             "counters %llu. Given up before their decode, the game holding a mip of their cut no more, %llu (%llu "
             "meshes); mips changed with nothing lost %llu; given up out of view %llu.",
             d(n.stale_decodes, o.stale_decodes), d(n.stale_triangles, o.stale_triangles),
             d(n.sized_past_meshlet, o.sized_past_meshlet), d(n.decodes_unchecked, o.decodes_unchecked),
             d(n.generations_lost, o.generations_lost), d(n.meshes_lost, o.meshes_lost),
             d(n.tables_moved, o.tables_moved), d(n.rebuilds_parted, o.rebuilds_parted));
    lines.push_back(line);
  }
  {
    const PassTimes::Window w = pass_times_.TakeWindow();
    snprintf(line, sizeof(line),
             "The sun's pass this window (build 3 (7b)): %zu timed, median %.3f ms, the slowest %.3f ms, over 1 ms "
             "%zu; spikes %llu, checks they started %llu.",
             w.count, w.median, w.slowest, w.over_1ms, d(n.pass_spikes, o.pass_spikes),
             d(n.spike_checks, o.spike_checks));
    lines.push_back(line);
  }
  uint32_t masked_groups = 0, albedo_groups = 0;
  for (const auto& [fp, g] : groups_) {
    masked_groups += g.masks.seen_frame != 0 && frame_ - g.masks.seen_frame <= kCaptureSeenFrames;
    albedo_groups += g.albedo.seen_frame != 0 && frame_ - g.albedo.seen_frame <= kCaptureSeenFrames;
  }
  snprintf(line, sizeof(line),
           "Masks this window: masked prepass surveys %llu, groups it found lately %u; rounds %llu (in a list that "
           "drew their group %llu, claimed materials %llu), materials captured: masked %llu, opaque %llu, "
           "transparent %llu, not planned for want of room %llu; pool slots in use %u of %u, refined %llu, short "
           "rounds %llu; dispatches past a list's room %llu.",
           d(n.surveys[Index(PassKind::kMasked)], o.surveys[Index(PassKind::kMasked)]), masked_groups,
           d(n.mask_rounds, o.mask_rounds), d(n.mask_rounds_found, o.mask_rounds_found),
           d(n.mask_rounds_claimed, o.mask_rounds_claimed), d(n.masks_masked, o.masks_masked),
           d(n.masks_opaque, o.masks_opaque), d(n.masks_transparent, o.masks_transparent),
           d(n.masks_no_room, o.masks_no_room), static_cast<unsigned>(mask_alloc_.in_use() / 256),
           std::min<uint32_t>(settings_.mask_slots, 4096), d(n.masks_refined, o.masks_refined),
           d(n.mask_rounds_partial, o.mask_rounds_partial), d(n.masks_not_kept, o.masks_not_kept));
  lines.push_back(line);
  snprintf(line, sizeof(line),
           "Albedo this window (stage 4): base pass surveys of the materials %llu, groups they found lately %u; rounds "
           "%llu (in a list that drew their group %llu, claimed materials %llu), materials captured: with a tile %llu, "
           "without a colour tile %llu, not "
           "planned for want of room %llu; tiles in use %u of %u, short rounds %llu. Sections: slots taken %llu "
           "(without room %llu), "
           "cleared %llu, in use %u of %u; scenes that sampled %llu; sections without a mesh record %llu.",
           d(n.surveys[Index(PassKind::kAlbedo)], o.surveys[Index(PassKind::kAlbedo)]), albedo_groups,
           d(n.albedo_rounds, o.albedo_rounds), d(n.albedo_rounds_found, o.albedo_rounds_found),
           d(n.albedo_rounds_claimed, o.albedo_rounds_claimed), d(n.albedo_tiles, o.albedo_tiles),
           d(n.albedo_none, o.albedo_none), d(n.albedo_no_room, o.albedo_no_room),
           static_cast<unsigned>(albedo_alloc_.in_use() / 256), albedo_tiles_,
           d(n.albedo_rounds_partial, o.albedo_rounds_partial), d(n.section_slots_taken, o.section_slots_taken),
           d(n.section_no_room, o.section_no_room), d(n.section_resets, o.section_resets),
           static_cast<unsigned>(section_alloc_.in_use() / 256), section_slots_,
           d(n.section_samplings, o.section_samplings), d(n.draw_records_no_room, o.draw_records_no_room));
  lines.push_back(line);
  for (auto& [fp, g] : groups_) {
    if (g.logged || g.found_frame[kC] == 0 || !g.has_origin) continue;
    g.logged = true;
    snprintf(line, sizeof(line),
             "New group %s (global %u): %u control points, %u prefabs, %u meshes, %u meshlets (pool %u), %u "
             "vertices; origin %.0f %.0f %.0f; least size %.2g.",
             Hex(fp).c_str(), g.global, g.counts[kC][0], g.counts[kC][1], g.counts[kC][2], g.counts[kM][1],
             g.counts[g.found_frame[kB] != 0 ? kB : kS][1], g.counts[g.found_frame[kB] != 0 ? kB : kS][4] / 3,
             g.origin[0], g.origin[1], g.origin[2], g.least_size);
    lines.push_back(line);
  }
  for (std::string& note : decode_notes_) lines.push_back(std::move(note));
  decode_notes_.clear();
  if (decode_notes_dropped_ != 0)
    lines.push_back("(" + std::to_string(decode_notes_dropped_) + " more decode matches this window.)");
  decode_notes_dropped_ = 0;
  for (std::string& note : notes_) lines.push_back(std::move(note));
  notes_.clear();
  if (notes_dropped_ != 0) lines.push_back("(" + std::to_string(notes_dropped_) + " more group notes this window.)");
  notes_dropped_ = 0;
  most_builds_ = 0;
  late_notes_ = 0;
  guard_notes_ = 0;
  spike_notes_ = 0;
  reported_ = stats_;
  reported_frame_ = frame_;
  return lines;
}

std::vector<CheckResult> Manager::Impl::TakeChecks() {
  std::lock_guard lock(mutex_);
  std::vector<CheckResult> taken;
  taken.swap(checks_);
  return taken;
}

Manager::Stats Manager::Impl::stats() {
  std::lock_guard lock(mutex_);
  return stats_;
}

void Manager::Impl::InUse(uint64_t bytes[5]) {
  std::lock_guard lock(mutex_);
  bytes[0] = copies_alloc_.in_use();
  bytes[1] = work_alloc_.in_use();
  bytes[2] = soup_alloc_.in_use();
  bytes[3] = blas_alloc_.in_use();
  bytes[4] = scratch_alloc_.in_use();
}

uint32_t Manager::Impl::status_words_in_use() {
  std::lock_guard lock(mutex_);
  return copy_words_.in_use() + work_words_.in_use();
}

uint32_t Manager::Impl::capture_rounds_in_flight() {
  std::lock_guard lock(mutex_);
  uint32_t rounds = 0;
  for (const auto& [fp, g] : groups_) rounds += g.masks.round.active + g.albedo.round.active;
  return rounds;
}

uint32_t Manager::Impl::compactions_left() {
  std::lock_guard lock(mutex_);
  size_t left = 0;
  for (const auto& [fp, g] : groups_) left += g.active.to_compact + g.next.to_compact;
  for (const Slot& s : slots_) left += s.compactions.size();
  return static_cast<uint32_t>(left);
}

Manager::Manager() : impl_(std::make_unique<Impl>()) {}
Manager::~Manager() = default;

bool Manager::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  return impl_->Initialize(device, settings, error);
}
void Manager::Shutdown() {
  impl_->Shutdown();
}
bool Manager::Wants(PassKind kind) const {
  return impl_->wants_[static_cast<int>(kind)].load(std::memory_order_relaxed);
}
bool Manager::base_surveys_wanted() const {
  return impl_->base_surveys_;
}
bool Manager::AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game) {
  return impl_->AtChainDispatch(list, work, game);
}
bool Manager::WantsDraws() const {
  return impl_->draws_wanted_.load(std::memory_order_relaxed);
}
bool Manager::WantsNonCasters() const {
  return impl_->noncasters_wanted_.load(std::memory_order_relaxed);
}
void Manager::SetWantNonCasterProps(bool want) {
  impl_->noncaster_props_wanted_.store(want, std::memory_order_relaxed);
}
bool Manager::WantsNonCasterProps() const {
  return impl_->noncaster_props_wanted_.load(std::memory_order_relaxed);
}
void Manager::SetWantNonCasterSkinned(bool want) {
  impl_->noncaster_skinned_wanted_.store(want, std::memory_order_relaxed);
}
void Manager::SetNonCasterSkinnedCast(bool cast) {
  impl_->noncaster_skinned_cast_.store(cast, std::memory_order_relaxed);
}
bool Manager::CastsNow(bool casts, bool skinned) const {
  return impl_->CastsNow(casts, skinned);
}
bool Manager::TakesDraw(bool casts, bool skinned) const {
  return impl_->TakesDraw(casts, skinned);
}
bool Manager::EveryFrame(bool skinned) const {
  return impl_->EveryFrame(skinned);
}
bool Manager::ReplayKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps,
                         size_t count) {
  return impl_->ReplayKept(list, work, heaps, count);
}
void Manager::DropKept(ListWork* work) {
  impl_->DropKept(work);
}
void Manager::AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                             const DepthInfo& depth) {
  impl_->AtBaseDispatch(work, game, heap, depth);
}
void Manager::AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  impl_->AtMaskedDispatch(work, game, heap);
}
void Manager::AtAlbedoDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  impl_->AtAlbedoDispatch(work, game, heap);
}
void Manager::AtClose(ID3D12GraphicsCommandList* list, ListWork* work) {
  impl_->AtClose(list, work);
  gpu_crash::Mark(list, gpu_crash::Marker::kEnds);
}
void Manager::ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work) {
  impl_->ReturnToCommon(list, work);
}
void Manager::AtExecute(ID3D12CommandQueue* queue, ListWork* work) {
  impl_->AtExecute(queue, work);
}
void Manager::AtReset(ListWork* work) {
  impl_->AtReset(work);
}
void Manager::AtPresent(const float* to_sun) {
  impl_->AtPresent(to_sun);
}
void Manager::RequestCheck() {
  impl_->check_wanted_ = true;
}
void Manager::WantPlaces() {
  impl_->places_wanted_ = true;
}
void Manager::AlphaLimits(uint32_t limits[3]) const {
  impl_->AlphaLimits(limits);
}
bool Manager::AtLightDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                          uint64_t view_key, SceneView* scene, std::string* why, TimingKind pass,
                          ID3D12DescriptorHeap* bound_heap) {
  return impl_->AtLightDraw(list, work, view, view_key, scene, why, pass, bound_heap);
}
bool Manager::AtGiPass(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                       uint64_t view_key, SceneView* scene, std::string* why, ID3D12DescriptorHeap* bound_heap) {
  return impl_->AtGiPass(list, work, view, view_key, scene, why, bound_heap);
}
void Manager::NextPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind next) {
  impl_->NextPassTiming(list, work, next);
}
void Manager::BeginPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind kind) {
  impl_->BeginPassTiming(list, work, kind);
}
void Manager::AtPassDone(ID3D12GraphicsCommandList* list, ListWork* work) {
  impl_->AtPassDone(list, work);
}
void Manager::SetSceneOn(bool on) {
  impl_->scene_on_ = on;
}
std::vector<std::string> Manager::Report() {
  return impl_->Report();
}
std::vector<CheckResult> Manager::TakeChecks() {
  return impl_->TakeChecks();
}
Manager::Stats Manager::stats() {
  return impl_->stats();
}
bool Manager::CutOf(uint64_t fingerprint, CutView* view) {
  return impl_->CutOf(fingerprint, view);
}
bool Manager::SoupOf(uint64_t fingerprint, std::vector<uint32_t>* mesh_first, std::vector<uint32_t>* mesh_triangles) {
  return impl_->SoupOf(fingerprint, mesh_first, mesh_triangles);
}
bool Manager::GroupOf(uint64_t fingerprint, GroupView* view) {
  return impl_->GroupOf(fingerprint, view);
}
void Manager::NoteFit(const FitJudgement& judgement) {
  impl_->NoteFit(judgement);
}
uint32_t Manager::NoteCut() {
  return impl_->NoteCut();
}
void Manager::NoteCutGoesOn() {
  impl_->NoteCutGoesOn();
}
uint32_t Manager::absent_groups() {
  return impl_->absent_groups();
}
bool Manager::CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes) {
  return impl_->CopyOf(fingerprint, kind, array, offset, bytes);
}
bool Manager::Ready(uint64_t fingerprint) {
  return impl_->Ready(fingerprint);
}
size_t Manager::group_count() {
  return impl_->group_count();
}
uint32_t Manager::kept_groups() {
  return impl_->kept_groups();
}
void Manager::SetKeep(uint32_t unseen_frames, uint32_t free_percent) {
  impl_->SetKeep(unseen_frames, free_percent);
}
void Manager::SetCoarsenFrames(uint32_t frames) {
  impl_->SetCoarsenFrames(frames);
}
void Manager::SetLeastSize(uint32_t percent) {
  impl_->SetLeastSize(percent);
}
void Manager::NoteShot(uint32_t view_frame) {
  impl_->NoteShot(view_frame);
}
Manager::EnvironmentView Manager::EnvironmentOf(uint32_t serial) {
  return impl_->EnvironmentOf(serial);
}
uint32_t Manager::status_words_in_use() {
  return impl_->status_words_in_use();
}
void Manager::InUse(uint64_t bytes[5]) {
  impl_->InUse(bytes);
}
ID3D12Resource* Manager::copies() const {
  return impl_->copies_;
}
ID3D12Resource* Manager::work_buffer() const {
  return impl_->work_;
}
ID3D12Resource* Manager::soup() const {
  return impl_->soup_;
}
ID3D12Resource* Manager::soup_uv() const {
  return impl_->soup_uv_;
}
ID3D12Resource* Manager::masks() const {
  return impl_->masks_;
}
D3D12_GPU_VIRTUAL_ADDRESS Manager::WriteLampPattern(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t key) {
  if (!impl_->masks_ || (key & FF7RT_PATTERN_BIT) == 0) return 0;
  Impl::Use(list, impl_->masks_, &work->masks, ListWork::State::kUav);
  return impl_->masks_->GetGPUVirtualAddress() + uint64_t{impl_->mask_slots_} * survey::kMaskSlotBytes +
         (key & (FF7RT_PATTERN_SLOTS - 1)) * FF7RT_PATTERN_BYTES;
}

ID3D12Resource* Manager::records() const {
  return impl_->records_;
}
ID3D12Resource* Manager::albedo() const {
  return impl_->albedo_;
}
ID3D12Resource* Manager::albedo_records() const {
  return impl_->albedo_records_;
}
uint32_t Manager::albedo_tiles() const {
  return impl_->albedo_tiles_;
}
uint32_t Manager::last_scene_copies() const {
  return impl_->last_scene_copies_;
}
ID3D12Resource* Manager::section_albedo() const {
  return impl_->section_albedo_;
}
uint32_t Manager::section_slots() const {
  return impl_->section_slots_;
}
uint32_t Manager::section_slots_in_use() const {
  return static_cast<uint32_t>(impl_->section_alloc_.in_use() / 256);
}
std::vector<uint32_t> Manager::SectionSlots() {
  return impl_->SectionSlots();
}
ID3D12Resource* Manager::tlas() const {
  return impl_->check_region_ < Impl::kSceneRegions ? impl_->scene_tlas_[impl_->check_region_] : nullptr;
}
ID3D12Resource* Manager::instances() const {
  return impl_->scene_instances_;
}
uint64_t Manager::instances_offset() const {
  return uint64_t{impl_->check_region_ % Impl::kSceneRegions} * impl_->scene_capacity_ * 64;
}
bool Manager::SceneOf(uint64_t view_key, SceneCounts* counts) {
  return impl_->SceneOf(view_key, counts);
}
uint32_t Manager::SceneInstances(uint64_t view_key) {
  SceneCounts c;
  return impl_->SceneOf(view_key, &c) ? c.environment + c.draws : ~0u;
}
ID3D12Resource* Manager::draw_ring() const {
  return impl_->draw_instances_;
}
ID3D12Resource* Manager::stage_ring() const {
  return impl_->stage_;
}
uint32_t Manager::BoneRowsOf(uint64_t section) {
  return impl_->BoneRowsOf(section);
}
Manager::ListBlock Manager::KeptBlock(uint64_t serial) {
  return impl_->KeptBlock(serial);
}
bool Manager::PropOf(uint64_t section, PropView* view) const {
  return impl_->PropOf(section, view);
}
uint32_t Manager::DrawMaskSlot(uint64_t section) const {
  return impl_->DrawMaskSlot(section);
}
uint32_t Manager::RecordsOf(uint64_t fingerprint) {
  return impl_->RecordsOf(fingerprint);
}
bool Manager::MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots) {
  return impl_->MasksOf(fingerprint, table, slots);
}
bool Manager::AlbedoOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* tiles) {
  return impl_->AlbedoOf(fingerprint, table, tiles);
}
uint32_t Manager::mask_slots_in_use() const {
  return static_cast<uint32_t>(impl_->mask_alloc_.in_use() / 256);
}
uint32_t Manager::albedo_tiles_in_use() const {
  return static_cast<uint32_t>(impl_->albedo_alloc_.in_use() / 256);
}
uint32_t Manager::capture_rounds_in_flight() {
  return impl_->capture_rounds_in_flight();
}
uint32_t Manager::compactions_left() {
  return impl_->compactions_left();
}
std::vector<Manager::NamedBuffer> Manager::NamedBuffers() const {
  return impl_->NamedBuffers();
}
std::string Manager::DecodeCheckpoints() const {
  return impl_->DecodeCheckpoints();
}
std::string Manager::DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va) {
  return impl_->DescribeAddress(va);
}

}  // namespace ff7rt::capture
