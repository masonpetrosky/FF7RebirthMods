// Opaque LocalVF geometry. Decode the visible set at the prepass list's close. Take its
// transforms into this view's TLAS and build only missing shapes, after seeing their sizes.
// SPDX-License-Identifier: MIT
#include <algorithm>
#include <bit>
#include <cstring>

#include "capture/capture_internal.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

void Manager::Impl::ResetMeshlets() {
  mesh_addresses_.assign(FF7RT_MESH_CACHE, {});
  mesh_entries_.assign(FF7RT_MESH_CACHE, {});
  for (auto& v : mesh_views_) v = {};
  mesh_bytes_ = mesh_sweep_ = 0;
  mesh_capacity_ = 16384;
  mesh_last_ = kNoFrame;
}

uint32_t Manager::Impl::MeshViewFor(uint64_t key) {
  if (key == 0) return kNoWord;
  uint32_t idle = kNoWord;
  for (uint32_t j = 0; j < kMeshViews; ++j) {
    if (mesh_views_[j].key == key) return j;
    if (!mesh_views_[j].key) idle = j;
  }
  if (idle == kNoWord) return idle;
  MeshView& v = mesh_views_[idle];
  if (!work_alloc_.Allocate(FF7RT_MESH_BYTES, &v.arena)) return kNoWord;
  v.key = key;
  v.capacity = mesh_capacity_;
  memcpy(upload_bytes_ + kMeshTables + idle * kMeshTableBytes, mesh_addresses_.data(), kMeshTableBytes);
  return idle;
}

draws::MeshletView Manager::Impl::PinMeshView(uint32_t view, uint32_t slot) {
  MeshView& v = mesh_views_[view];
  slots_[slot].mesh_view = view;
  ++v.refs;
  return {work_->GetGPUVirtualAddress() + v.arena.offset,
          upload_->GetGPUVirtualAddress() + kMeshTables + view * kMeshTableBytes,
          upload_->GetGPUVirtualAddress() + kMeshFlags + slot * 16};
}

// Recording order is not execution order. Only the first list that actually runs clears
// the shared scratch area. The view's last reader on the queue is normally its scene.
void Manager::Impl::SubmitMeshletList(uint32_t slot) {
  const Slot& s = slots_[slot];
  if (s.mesh_view == kNoWord || !s.mesh_builds.empty()) return;
  MeshView& v = mesh_views_[s.mesh_view];
  const uint32_t first = !v.submitted;
  memcpy(upload_bytes_ + kMeshFlags + slot * 16, &first, 4);
  v.submitted = true;
}

void Manager::Impl::FinishMeshletList(Slot& s, bool executed) {
  if (s.mesh_view == kNoWord) return;
  MeshView& v = mesh_views_[s.mesh_view];
  for (uint32_t i : s.mesh_builds) {
    MeshEntry& entry = mesh_entries_[i];
    if (executed) {
      mesh_addresses_[i].address = blas_->GetGPUVirtualAddress() + entry.result.offset;
      entry.building = false;
      entry.last = frame_;
      ++stats_.meshlet_builds;
    } else {
      mesh_bytes_ -= entry.result.bytes;
      blas_alloc_.FreeNow(entry.result);
      mesh_addresses_[i] = {};
      entry = {};
    }
  }
  s.mesh_view = kNoWord;
  if (--v.refs == 0 && v.requests.empty()) {
    work_alloc_.FreeNow(v.arena);
    v.arena = {};
    v.key = 0;
    v.submitted = false;
  }
}

bool Manager::Impl::RecordMeshletProps(ID3D12GraphicsCommandList* list, ListWork* work) {
  const auto& sections = work->meshlets;
  const auto count = static_cast<uint32_t>(sections.size());
  stats_.meshlet_draws += count;
  if (!work_ || !blas_ || !scratch_ || !draws::ready() || count == 0) return false;
  const auto key = sections.front().view_key;
  if (key == 0 || std::any_of(sections.begin(), sections.end(), [=](const auto& s) { return s.view_key != key; })) {
    ++stats_.meshlet_mixed;
    return false;
  }
  const uint32_t slot = AllocateSlot(Purpose::kSurvey);  // a fence with no survey
  if (slot == kSlots) return false;
  if (mesh_last_ == kNoFrame || frame_ - mesh_last_ > 8) mesh_capacity_ = 16384;
  mesh_last_ = frame_;
  const uint32_t view = MeshViewFor(key);
  if (view == kNoWord) {
    ++stats_.meshlet_space;
    slots_[slot].Reset();
    return false;
  }
  work->records.push_back(slot);
  const uint32_t timing = BeginTiming(list);
  gpu_crash::Mark(list, gpu_crash::Marker::kCloseStage);
  Use(list, work_, &work->work, ListWork::State::kUav);
  draws::PlaceMeshlets(list, sections.data(), count, PinMeshView(view, slot));
  EndTiming(list, work, timing, kDraws);
  ++stats_.meshlet_lists;
  return true;
}

uint32_t Manager::Impl::RecordMeshletInstances(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t key,
                                               uint32_t slot, uint32_t first) {
  if (!key || mesh_last_ == kNoFrame || frame_ - mesh_last_ > 4) return 0;
  const uint32_t view = MeshViewFor(key);
  if (view == kNoWord) {
    ++stats_.meshlet_space;
    return 0;
  }
  MeshView& v = mesh_views_[view];
  Use(list, work_, &work->work, ListWork::State::kUav);
  draws::GatherMeshlets(list, PinMeshView(view, slot), scene_instances_->GetGPUVirtualAddress() + uint64_t{first} * 64,
                        v.capacity);
  compute::UavBarrier(list);
  if (!AddBulk(slot, Bulk::What::kMeshlets, 0, 0, {v.arena.offset, FF7RT_MESH_REPORT})) ++stats_.meshlet_space;
  return v.capacity;
}

void Manager::Impl::ReadMeshletRequests(Slot& s, const Bulk& b) {
  if (s.mesh_view == kNoWord || b.readback.bytes < FF7RT_MESH_REPORT) return;
  MeshView& v = mesh_views_[s.mesh_view];
  const uint8_t* report = bulk_bytes_ + b.readback.offset;
  uint32_t header[6];
  memcpy(header, report, sizeof(header));
  const uint32_t placements = header[0], requested = header[1], missing = header[3];
  ++stats_.meshlet_frames;
  stats_.meshlet_triangles += header[2];
  stats_.meshlet_misses += missing;
  stats_.meshlet_copies += header[4];
  stats_.meshlet_bad += header[5];
  stats_.meshlet_placed += std::min(placements, v.capacity);
  if (placements > v.capacity) ++stats_.meshlet_overflows;
  const uint32_t count = std::min<uint32_t>(requested, FF7RT_MESH_REQUESTS);
  stats_.meshlet_deferred += requested - count;
  // A turn can increase the visible set severalfold before this readback comes back.
  // Keep enough slots for a cut, even when the last frame faced a blank wall.
  const uint32_t demand = std::min<uint32_t>(FF7RT_MESH_INSTANCES, placements + missing);
  mesh_capacity_ = demand > 8192 ? FF7RT_MESH_INSTANCES : 16384;
  for (uint32_t word = 0; word < FF7RT_MESH_CACHE / 32; ++word) {
    uint32_t used;
    memcpy(&used, report + FF7RT_MESH_USED + word * 4, 4);
    for (; used; used &= used - 1) mesh_entries_[32 * word + std::countr_zero(used)].last = frame_;
  }
  if (count) {
    v.requests.resize(count);
    memcpy(v.requests.data(), report + FF7RT_MESH_KEYS, count * sizeof(MeshKey));
  }
}

// Each request is at most 128 triangles. The fixed stride is only staging. Build at
// the exact count. Never publish an address for an unsubmitted or unfinished list.
void Manager::Impl::RecordMeshletBuilds(ID3D12GraphicsCommandList* list, ListWork* work) {
  for (uint32_t view = 0; view < kMeshViews; ++view) {
    MeshView& v = mesh_views_[view];
    if (v.requests.empty()) continue;
    ID3D12GraphicsCommandList4* list4 = nullptr;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) return;
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) {
      list4->Release();
      return;
    }
    Slot& s = slots_[slot];
    PinMeshView(view, slot);
    const uint32_t timing = BeginTiming(list);
    Use(list, work_, &work->work, ListWork::State::kRead);
    gpu_crash::Mark(list, gpu_crash::Marker::kCloseBlas);
    const uint32_t budget = static_cast<uint32_t>(std::min<uint64_t>(96u << 20, blas_bytes_ / 8));
    const auto evict = [&](uint32_t pos) {
      MeshEntry& e = mesh_entries_[pos];
      if (e.building || !e.result.bytes || frame_ - e.last <= 120) return;
      blas_alloc_.Free(e.result, frame_);
      mesh_bytes_ -= e.result.bytes;
      mesh_addresses_[pos] = {};
      e = {};
      ++stats_.meshlet_evicted;
    };
    if (mesh_bytes_ > budget * 3 / 4) {
      for (uint32_t j = 0; j < FF7RT_MESH_CACHE / 8; ++j) evict(mesh_sweep_++ & (FF7RT_MESH_CACHE - 1));
    }
    for (uint32_t i = 0; i < v.requests.size(); ++i) {
      const MeshKey req = v.requests[i];
      if (!req.key || !req.triangles || req.triangles > FF7RT_MESH_MAX_TRIS) continue;
      uint32_t at = kNoWord;
      bool known = false;
      for (uint32_t j = 0; j < FF7RT_MESH_PROBES; ++j) {
        const uint32_t pos = (static_cast<uint32_t>(req.key) + j) & (FF7RT_MESH_CACHE - 1);
        if (mesh_addresses_[pos].key == req.key) {
          mesh_entries_[pos].last = frame_;
          known = true;
          break;
        }
        if (at == kNoWord) {
          evict(pos);
          if (!mesh_addresses_[pos].key) at = pos;
        }
      }
      if (known) continue;
      if (at == kNoWord || mesh_bytes_ >= budget) {
        ++stats_.meshlet_deferred;
        continue;
      }
      const uint64_t base = work_->GetGPUVirtualAddress() + v.arena.offset + FF7RT_MESH_VERT;
      const auto flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
      D3D12_RAYTRACING_GEOMETRY_DESC geometry{};
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc{};
      desc.Inputs = accel::BlasInput({base + i * (FF7RT_MESH_MAX_TRIS * 36), req.triangles}, &geometry, flags);
      const uint64_t token = (1ull << 63) | req.triangles;
      auto it = draw_prebuilds_.find(token);
      if (it == draw_prebuilds_.end()) {
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
        device5_->GetRaytracingAccelerationStructurePrebuildInfo(&desc.Inputs, &info);
        it = draw_prebuilds_.emplace(token, info).first;
      }
      const auto& sizes = it->second;
      Range result{}, scratch{};
      if (!sizes.ResultDataMaxSizeInBytes || sizes.ResultDataMaxSizeInBytes > blas_bytes_ ||
          sizes.ScratchDataSizeInBytes > scratch_bytes_ ||
          blas_alloc_.free_bytes() < sizes.ResultDataMaxSizeInBytes + blas_bytes_ / 10 ||
          !blas_alloc_.Allocate(static_cast<uint32_t>(sizes.ResultDataMaxSizeInBytes), &result) ||
          !scratch_alloc_.Allocate(static_cast<uint32_t>(sizes.ScratchDataSizeInBytes), &scratch)) {
        blas_alloc_.FreeNow(result);
        ++stats_.meshlet_deferred;
        continue;
      }
      desc.DestAccelerationStructureData = blas_->GetGPUVirtualAddress() + result.offset;
      desc.ScratchAccelerationStructureData = scratch_->GetGPUVirtualAddress() + scratch.offset;
      list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
      mesh_entries_[at] = {result, frame_, true};
      mesh_addresses_[at] = {req.key, 0};
      mesh_bytes_ += result.bytes;
      s.mesh_builds.push_back(at);
      s.scratch.push_back(scratch);
    }
    list4->Release();
    v.requests.clear();
    if (!s.mesh_builds.empty()) compute::UavBarrier(list);
    EndTiming(list, work, timing, kDraws);
    work->records.push_back(slot);
  }
}

}  // namespace ff7rt::capture
