// Device resource creation and teardown for the capture manager.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "capture/capture_manager.hpp"
#include "capture/group_instances.h"
#include "capture/native_leaf.hpp"
#include "geometry/foliage_pose.hpp"
#include "geometry/scene_places.h"
#include "geometry/wind_pose.hpp"
#include "geometry/wind_probe.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"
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
#include "lamps/lamp_pattern.h"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Setup

bool Manager::Impl::Initialize(ID3D12Device* device, const Settings& settings, std::string* error) {
  device_ = device;
  settings_ = settings;
  builds_ = FrameBuildSchedule(settings.blas_builds_per_frame, settings.blas_triangles_per_frame);
  settings_.max_rebuilding = std::max<uint32_t>(settings_.max_rebuilding, 1);
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5_)))) {
    *error = "no ID3D12Device5 (ray tracing)";
    return false;
  }
  if (settings_.foliage_wind) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
        options.TiledResourcesTier < D3D12_TILED_RESOURCES_TIER_2 || settings.wind_pose)
      settings_.foliage_wind = false;
  }
  const bool wind = settings.wind_pose || settings_.foliage_wind;
  if (!survey::Initialize(device, error, settings.owned_uv, settings.wind_map || settings_.foliage_wind) ||
      !capture::Initialize(device, error) || !draws::Initialize(device, error))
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
  // Preserve the packed mask allocation under pressure or when disabled.
  const uint64_t pool_bytes = uint64_t{settings.mask_slots} * survey::kMaskSlotBytes + leaf::kPatterns;
  if (settings.native_vegetation && settings.mask_slots <= 4096 && leaf::cache.Open(device)) {
    masks_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, pool_bytes + leaf::kExtra, uav,
                                 D3D12_RESOURCE_STATE_COMMON);
  }
  if (!masks_) {
    leaf::cache.Release();
    if (!leaf::cache.Open(device, false)) {
      *error = "depth check view heap unavailable";
      return false;
    }
    masks_ = compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, pool_bytes, uav, D3D12_RESOURCE_STATE_COMMON);
  }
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
  environment_root_ = compute::MakeRootSignature(
      device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data), compute::RootConstants(2, 0, 11)},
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
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 6, 0, volatile_data), compute::RootTable(&leaf::views[0]),
       compute::RootTable(&leaf::views[1]), compute::RootConstants(0, 97, 2)},
      "check", error, D3D12_ROOT_SIGNATURE_FLAG_NONE, &leaf::sampler);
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
      device, environment_root_, wind ? kEnvironmentWindPlace : kEnvironmentPlace,
      wind ? sizeof(kEnvironmentWindPlace) : sizeof(kEnvironmentPlace), "environment place", error);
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
  if (settings_.foliage_wind) {
    std::string reason;
    if (!InitializeFoliage(device, &reason)) {
      // No list has seen the optional ranges yet. Keep the ordinary instance table and static BLASes.
      ReleaseFoliage();
      settings_.foliage_wind = false;
      decode_notes_.push_back("Foliage wind disabled, using static geometry. " + reason);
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

bool Manager::Impl::InitializeFoliage(ID3D12Device* device, std::string* error) {
  if (!foliage::Initialize(device, &foliage_stage_root_, &foliage_stage_, &foliage_publish_, &foliage_root_,
                           &foliage_select_, &foliage_pose_, error))
    return false;
  UINT64 bytes = 0, scratch = 0;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> parts;
  for (UINT j = 0; j < 4; ++j) {
    const auto inputs = foliage::Inputs(soup_->GetGPUVirtualAddress(), j, &parts);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
    device5_->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);
    const UINT64 stride = (info.ResultDataMaxSizeInBytes + 255) & ~UINT64{255};
    if (!stride || stride > blas_bytes_ || !info.ScratchDataSizeInBytes) {
      *error = "invalid foliage pose geometry size";
      return false;
    }
    foliage_strides_[j] = static_cast<UINT>(stride);
    bytes += stride * foliage::kSlots[j];
    const UINT64 workspace = std::max(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes);
    if (workspace > scratch_bytes_) {
      *error = "invalid foliage scratch size";
      return false;
    }
    foliage_scratch_[j] = static_cast<UINT>((workspace + 255) & ~UINT64{255});
    scratch += uint64_t{foliage_scratch_[j]} * foliage::kSlots[j];
  }
  if (!work_alloc_.Allocate(foliage::kCacheBytes, &foliage_cache_)) {
    *error = "no room for the foliage wind clips";
    return false;
  }
  for (auto& p : foliage_) {
    if (bytes > blas_bytes_ || scratch > scratch_bytes_ ||
        !work_alloc_.Allocate(foliage::kTreePlacements + 19 * 16, &p.placements) ||
        p.placements.offset >= 0x80000000u ||
        !soup_alloc_.Allocate(foliage::kPoseTriangles + foliage::kTreeTriangles, &p.soup) ||
        !records_alloc_.Allocate((foliage::kPoses + 2) * 8, &p.records) ||
        !blas_alloc_.Allocate(static_cast<UINT>(bytes), &p.blas) ||
        !scratch_alloc_.Allocate(static_cast<UINT>(scratch), &p.scratch)) {
      *error = "no room for the foliage wind poses";
      return false;
    }
  }
  return true;
}

void Manager::Impl::ReleaseFoliage() {
  work_alloc_.FreeNow(foliage_cache_);
  for (const auto& p : foliage_) {
    work_alloc_.FreeNow(p.placements);
    soup_alloc_.FreeNow(p.soup);
    records_alloc_.FreeNow(p.records);
    blas_alloc_.FreeNow(p.blas);
    scratch_alloc_.FreeNow(p.scratch);
  }
  for (auto** p : {&foliage_stage_, &foliage_publish_, &foliage_select_, &foliage_pose_}) {
    compute::Release(*p);
    *p = nullptr;
  }
  compute::Release(foliage_root_);
  compute::Release(foliage_stage_root_);
  foliage_root_ = foliage_stage_root_ = nullptr;
  foliage_cache_ = {};
  foliage_ready_ = 0;
  foliage_report_ = 0;
  for (auto& p : foliage_) p = FoliageRegion{};
}

void Manager::Impl::Shutdown() {
  std::lock_guard lock(mutex_);
  leaf::cache.Release();
  ReleaseFoliage();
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
  builds_ = FrameBuildSchedule();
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
  history_ = {};
  for (EnvironmentRead& r : environment_reads_) r = EnvironmentRead{};
  environment_read_ = environment_step_ = 0;
  shot_ = 1;
  shot_frame_ = kNoWord;
  newest_view_frame_ = 0;
  view_frame_known_ = false;
  draw_ring_next_ = 0;
  stage_checked_ = 0;
  stage_written_ = {};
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
  section_root_ = nullptr;
  section_reset_pso_ = section_finalize_pso_ = nullptr;
  published_uploads_ = {};
  for (auto& slot : slots_) slot.views.reset();
  ++epoch_;
  preparing_ = 0;
  check_recorded_ = false;
  check_frame_bytes_ = 0;
  draw_prebuilds_.clear();
  draws::Shutdown();
  capture::Shutdown();
  ReleaseOwnList(&check_own_);
  ReleaseOwnList(&batch_own_);
  device5_ = nullptr;
  readback_bytes_ = bulk_bytes_ = upload_bytes_ = nullptr;
  groups_.clear();
  globals_.clear();
}

}  // namespace ff7rt::capture
