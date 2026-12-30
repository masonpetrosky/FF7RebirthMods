// Record environment survey, copy, decode and acceleration structure work.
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
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

bool Manager::Impl::AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game) {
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
  if (game.kind == PassKind::kCulling && watch_count_) {
    memcpy(requests + survey::kWatchOffset, watches_, watch_count_ * sizeof(watches_[0]));
    out.watch_count = watch_count_;
    out.residency_offset = kSlots * survey::kRecordStride;
    out.residency_bytes = kStatusBytes;
  }
  survey::Record(list, game, out);
  EndTiming(list, work, timing, kChainSurveys);
  work->records.push_back(slot);
  ++stats_.surveys[k];
  stats_.requests_sent += s.requests.size();
  return true;
}

void Manager::Impl::AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                                   const DepthInfo& depth) {
  if (work->bases.size() < 32) work->bases.push_back({game, heap});
  work->mesh_pass = true;
  if (depth.depth != nullptr) {
    work->depth = depth;
    work->depth_touched = false;
  }
}

void Manager::Impl::AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  std::lock_guard lock(mutex_);
  if (work->masked.size() < 8) work->masked.push_back({game, heap});
  else ++stats_.masks_not_kept;
  work->mesh_pass = true;
}

void Manager::Impl::AtAlbedoDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap) {
  std::lock_guard lock(mutex_);
  if (work->materials.size() < 16) work->materials.push_back({game, heap});
  work->mesh_pass = true;
}

bool Manager::Impl::CopiesDone(const Group& g) {
  return g.copy[kC].done && g.copy[kM].done && (g.copy[kL].done || (g.prefabs_known && !g.lod_prefabs));
}

bool Manager::Impl::RoundDue(const Group::Capture& c) const {
  if (c.round.active || c.seen_frame == 0 || frame_ - c.seen_frame > kCaptureSeenFrames) return false;
  return frame_ >= c.next_round;
}

// The captures of this list's dispatches (docs/plan.md, stage 0 design 2 for the masks at the masked prepass, stage 4
// for the albedo at the base pass): rounds for the groups a survey of that pass found lately whose turn this list is
// (Group::Capture's target), a survey per dispatch with every round's request (a round runs in every dispatch of the
// list that draws its group, each claiming and copying its own materials: game_survey.hlsl "Masks" and "Albedo"), the
// rounds' lists read back with the last. With `heaps` (RecordKept: before a compute dispatch of the game's) only the
// dispatches of those heaps, which stay bound. True when anything was recorded.
bool Manager::Impl::RecordCaptures(ID3D12GraphicsCommandList* list, ListWork* work, CaptureKind kind,
                                   ID3D12DescriptorHeap* const* heaps, size_t heap_count) {
  const bool masks = kind == CaptureKind::kMasks;
  const std::vector<ListWork::Base>& dispatches = masks ? work->masked : work->materials;
  ID3D12Resource* const pool = masks ? masks_ : albedo_;
  if (dispatches.empty() || pool == nullptr) return false;
  const auto usable = [&](const ListWork::Base& m) {
    if (heaps == nullptr) return true;
    for (size_t i = 0; i < heap_count; ++i)
      if (heaps[i] == m.heap) return true;
    return false;
  };
  size_t usable_count = 0;
  for (const ListWork::Base& m : dispatches) usable_count += usable(m);
  stats_.replays_dropped += dispatches.size() - usable_count;
  if (usable_count == 0) return false;
  // This list's place among the frame's lists with dispatches of the pass, in close order.
  CaptureCloses& closes = capture_closes_[masks ? 0 : 1];
  if (closes.frame != frame_) {
    if (closes.count != 0) closes.lists = closes.count;
    closes.frame = frame_;
    closes.count = 0;
  }
  const uint32_t place = closes.count++;
  Allocator& pool_alloc = masks ? mask_alloc_ : albedo_alloc_;
  const uint32_t claims = masks ? survey::kMaskClaims : survey::kAlbedoClaims;
  const uint32_t table_words = masks ? survey::kMaskTableWords : survey::kAlbedoMaterials;
  const uint32_t list_bytes = masks ? survey::kMaskListBytes : survey::kAlbedoListBytes;
  const uint32_t pool_slots = masks ? std::min<uint32_t>(settings_.mask_slots, 4096) : albedo_tiles_;
  uint64_t& no_room = masks ? stats_.masks_no_room : stats_.albedo_no_room;
  std::vector<uint64_t> rounds;
  bool cleared = false;
  const D3D12_GPU_VIRTUAL_ADDRESS work_va = work_->GetGPUVirtualAddress();
  for (auto& [fp, g] : groups_) {
    if (rounds.size() == kCaptureRoundsPerClose) break;
    Group::Capture& c = masks ? g.masks : g.albedo;
    if (!RoundDue(c) || place < c.target % closes.lists) continue;  // a later list's turn
    if (c.table.bytes == 0) {  // the group's table: zeroed in this list, before its first round
      if (!work_alloc_.Allocate(4 * table_words, &c.table)) {
        ++no_room;
        break;
      }
      Use(list, work_, &work->work, ListWork::State::kUav);
      draws::RecordClearCounters(list, work_va, c.table.offset, table_words);
      cleared = true;
    }
    Group::Capture::Round& r = c.round;
    Range slots;
    if (!pool_alloc.AllocateSlots(claims, &slots)) {
      ++no_room;
      break;
    }
    if (!work_alloc_.Allocate(list_bytes, &r.list)) {
      pool_alloc.FreeNow(slots);
      ++no_room;
      break;
    }
    if (!work_words_.Take(&r.status_word)) {
      pool_alloc.FreeNow(slots);
      work_alloc_.FreeNow(r.list);
      r = Group::Capture::Round{};
      ++stats_.no_status;
      break;
    }
    Use(list, work_, &work->work, ListWork::State::kUav);
    draws::RecordClearCounters(list, work_va, r.list.offset, 4);  // the claim count
    cleared = true;
    r.first_slot = slots.offset / 256;
    r.capacity = slots.bytes / 256;
    r.ticket = Ticket();
    r.active = true;
    rounds.push_back(fp);
  }
  if (cleared) compute::UavBarrier(list);
  if (rounds.empty() && !(masks ? masked_surveys_ : albedo_surveys_)) return cleared;
  const PassKind pass = masks ? PassKind::kMasked : PassKind::kAlbedo;
  ID3D12DescriptorHeap* bound = nullptr;
  const uint32_t timing = BeginTiming(list);
  uint32_t last = kSlots;
  for (const ListWork::Base& m : dispatches) {
    if (!usable(m)) continue;
    const uint32_t slot = AllocateSlot(Purpose::kSurvey);
    if (slot == kSlots) break;
    Slot& s = slots_[slot];
    s.kind = pass;
    uint8_t* requests = upload_bytes_ + size_t{slot} * kRequestRegion;
    for (const uint64_t fp : rounds) {
      const Group::Capture& c = masks ? groups_[fp].masks : groups_[fp].albedo;
      void* const at = requests + s.requests.size() * survey::kRequestBytes;
      if (masks) {
        survey::MaskRequest q;
        q.fingerprint = fp;
        q.status_word = c.round.status_word;
        q.ticket = c.round.ticket;
        q.table = c.table.offset;
        q.list = c.round.list.offset;
        q.first_slot = c.round.first_slot;
        q.slots = pool_slots;
        q.capacity = c.round.capacity;
        survey::WriteMaskRequest(at, q);
      } else {
        survey::AlbedoRequest q;
        q.fingerprint = fp;
        q.status_word = c.round.status_word;
        q.ticket = c.round.ticket;
        q.table = c.table.offset;
        q.list = c.round.list.offset;
        q.first_tile = c.round.first_slot;
        q.tiles = pool_slots;
        q.capacity = c.round.capacity;
        survey::WriteAlbedoRequest(at, q);
      }
      s.requests.push_back({fp, c.round.ticket});
    }
    if (heaps == nullptr && m.heap != bound) {
      ID3D12DescriptorHeap* own[] = {m.heap};
      list->SetDescriptorHeaps(1, own);
      bound = m.heap;
    }
    Use(list, survey_, &work->survey, ListWork::State::kUav);
    Use(list, work_, &work->work, ListWork::State::kUav);
    if (!rounds.empty()) Use(list, pool, masks ? &work->masks : &work->albedo, ListWork::State::kUav);
    survey::Outputs out;
    out.survey = survey_->GetGPUVirtualAddress();
    out.survey_offset = slot * survey::kRecordStride;
    out.arena = work_va;
    out.arena_bytes = work_bytes_;
    out.requests = upload_->GetGPUVirtualAddress() + uint64_t{slot} * kRequestRegion;
    out.request_count = static_cast<uint32_t>(s.requests.size());
    if (!rounds.empty()) (masks ? out.masks : out.albedo) = pool->GetGPUVirtualAddress();
    survey::Record(list, m.game, out);
    work->records.push_back(slot);
    ++stats_.surveys[Index(pass)];
    last = slot;
  }
  EndTiming(list, work, timing, kBaseSurveys);
  // The rounds' lists, read after every dispatch's claims and copies; without a survey slot the rounds are undone.
  for (const uint64_t fp : rounds) {
    Group& g = groups_[fp];
    const Group::Capture& c = masks ? g.masks : g.albedo;
    if (last == kSlots ||
        !AddBulk(last, masks ? Bulk::What::kMaskList : Bulk::What::kAlbedoList, fp, c.round.ticket, c.round.list))
      EndRound(g, kind, nullptr);
  }
  return cleared || last != kSlots;
}

// Per generation in use its mesh records (mesh_records.hlsl), when it is new or its group's masks or albedo changed.
void Manager::Impl::RecordRecords(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (records_pso_ == nullptr) return;
  bool bound = false;
  uint32_t timing = kNoWord;
  for (auto& [fp, g] : groups_) {
    Generation& a = g.active;
    if (a.stage != Stage::kComplete || (a.records_masks == g.masks.version && a.records_albedo == g.albedo.version) ||
        g.copies[kC][2].bytes == 0 || a.mesh_base.bytes == 0)
      continue;
    const uint32_t meshes = static_cast<uint32_t>(a.triangles.size());
    if (a.records.bytes == 0 && (meshes == 0 || !records_alloc_.Allocate(meshes * 8, &a.records))) continue;
    const bool fresh = !a.records_written;  // mesh_records.hlsl: a learned colour there may be another mesh's
    if (!bound) {
      timing = BeginTiming(list);
      Use(list, copies_, &work->copies, ListWork::State::kRead);
      Use(list, records_, &work->records_state, ListWork::State::kUav);
      Use(list, albedo_records_, &work->albedo_records, ListWork::State::kUav);
      Use(list, work_, &work->work, ListWork::State::kUav);
      list->SetComputeRootSignature(records_root_);
      list->SetPipelineState(records_pso_);
      list->SetComputeRootUnorderedAccessView(1, records_->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(2, work_->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(3, albedo_records_->GetGPUVirtualAddress());
      bound = true;
    }
    list->SetComputeRootShaderResourceView(0, copies_->GetGPUVirtualAddress() + g.copies[kC][2].offset);
    const uint32_t constants[kRecordsSoupMap] = {meshes,
                                                 a.mesh_base.offset,
                                                 g.masks.table.bytes != 0 ? g.masks.table.offset : kNoWord,
                                                 a.records.offset / 8,
                                                 kRecords,
                                                 work_bytes_,
                                                 g.counts[kC][2],
                                                 g.albedo.table.bytes != 0 ? g.albedo.table.offset : kNoWord,
                                                 fresh ? 1u : 0u};
    list->SetComputeRoot32BitConstants(4, kRecordsSoupMap, constants, 0);
    list->SetComputeRoot32BitConstants(4, sizeof(survey::SoupMap) / 4, &a.decode.soup, kRecordsSoupMap);
    list->Dispatch((meshes + 63) / 64, 1, 1);
    // In-flight rays can still address the old slot with its old pitch. Start the usual
    // fence-aware quarantine only after recording the new references.
    for (const uint32_t slot : g.masks.replaced) mask_alloc_.Free({slot * 256, 256}, frame_);
    g.masks.replaced.clear();
    a.records_masks = g.masks.version;
    a.records_albedo = g.albedo.version;
    a.records_written = true;
    work->mesh_records.push_back(fp);
  }
  if (bound) {
    compute::UavBarrier(list);
    EndTiming(list, work, timing, kCuts);
  }
}

void Manager::Impl::EndRound(Group& g, CaptureKind kind, const uint8_t* list) {
  const bool masks = kind == CaptureKind::kMasks;
  Group::Capture& c = masks ? g.masks : g.albedo;
  Group::Capture::Round& r = c.round;
  if (!r.active) return;
  Allocator& pool = masks ? mask_alloc_ : albedo_alloc_;
  const uint32_t claims = masks ? survey::kMaskClaims : survey::kAlbedoClaims;
  uint32_t count = 0;
  if (list != nullptr) memcpy(&count, list, 4);
  // The list offsets are fixed, even if the round got a shorter span.
  count = std::min(count, r.capacity);
  for (uint32_t i = 0; i < r.capacity; ++i) {
    uint32_t record = 0;
    if (i < count) memcpy(&record, list + 16 + claims * 8 + 4 * i, 4);
    if (masks && i < count) {
      uint32_t old;
      memcpy(&old, list + 16 + claims * 12 + i * 4, 4);
      if (old != 0) ++stats_.masks_refined;
      if ((old & 0xC0000000u) == survey::kMaskMasked) {
        const auto it = std::find(c.slots.begin(), c.slots.end(), old & 4095u);
        if (it != c.slots.end()) {
          c.replaced.push_back(*it);
          c.slots.erase(it);
        }
      }
    }
    // A slot that holds a mask or a tile (survey::kMaskMasked, kAlbedoTile: the same top bits) is the group's now.
    if ((record & 0xC0000000u) == (masks ? survey::kMaskMasked : survey::kAlbedoTile)) {
      c.slots.push_back(r.first_slot + i);
      ++(masks ? stats_.masks_masked : stats_.albedo_tiles);
      continue;
    }
    if (masks && record == survey::kMaskOpaque) ++stats_.masks_opaque;
    if (masks && record == survey::kMaskTransparent) ++stats_.masks_transparent;
    if (!masks && record == survey::kAlbedoNone) ++stats_.albedo_none;
    // Unused: back at once when read back (the round's list is done on the GPU), else after the quarantine (an undone
    // round's list may still run).
    if (list != nullptr) pool.FreeNow({(r.first_slot + i) * 256, 256});
    else pool.Free({(r.first_slot + i) * 256, 256}, frame_);
  }
  // The next round: after one that claimed, in the same list again (a round claims at most `claims`); after one that
  // claimed nothing (its list drew none of the group's materials not yet captured), in the next list, until
  // kCaptureEmptyRounds in a row have gone round every list, then after a while; one undone (never run) at once.
  if (list == nullptr) {
    c.next_round = frame_ + kCaptureRetryFrames;
  } else {
    uint32_t found = 0;
    memcpy(&found, list + 8, 4);
    ++(masks ? stats_.mask_rounds : stats_.albedo_rounds);
    if (r.capacity < claims) ++(masks ? stats_.mask_rounds_partial : stats_.albedo_rounds_partial);
    if (found != 0) ++(masks ? stats_.mask_rounds_found : stats_.albedo_rounds_found);
    if (count != 0) {
      ++(masks ? stats_.mask_rounds_claimed : stats_.albedo_rounds_claimed);
      ++c.version;
      c.empty_rounds = 0;
      c.next_round = frame_ + kCaptureRoundFrames;
    } else if (++c.empty_rounds < kCaptureEmptyRounds) {
      ++c.target;
      c.next_round = frame_ + kCaptureRetryFrames;
    } else {
      ++c.target;
      c.empty_rounds = 0;
      c.next_round = frame_ + kCaptureIdleFrames;
    }
  }
  if (list != nullptr) work_alloc_.FreeNow(r.list);
  else work_alloc_.Free(r.list, frame_);
  work_words_.Give(r.status_word, frame_);
  r = Group::Capture::Round{};
}

void Manager::Impl::RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work) {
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
      g.cuts.Note(g.copied_mips_hash, CutHistory::Match::kSame, g.mips_verified);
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
      NoRoom("work", std::max(uint64_t{16} * in.mesh_count, uint64_t{8} * capacity), work_bytes_);
      return;
    }
    if (!work_alloc_.Allocate(8 * capacity, &entries)) {
      work_alloc_.FreeNow(runs);
      NoRoom("work", uint64_t{8} * capacity, work_bytes_);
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
  in.primitive_infos = copies + g.copies[kC][1].offset;  // which meshes are flat (no LOD hierarchy)
  in.prefab_count = g.counts[kC][1];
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
void Manager::Impl::RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (first_build_.Reserved(builds_this_frame_)) {
    if (environment_first_ == frame_) environment_first_ = frame_ + 1;
    return;
  }
  const auto over_budget = [&](uint64_t triangles) {
    return builds_this_frame_ != 0 && (builds_this_frame_ >= settings_.blas_builds_per_frame ||
                                       triangles_this_frame_ + triangles > settings_.blas_triangles_per_frame);
  };
  // While the game lights a view every frame, reserve the first build for the light's draw
  // batch. Its own close can spend the rest. A missed light costs at most one present.
  if (light_batch_frame_ != kNoFrame && light_batch_frame_ + 1 == frame_ && environment_first_ != frame_ &&
      settings_.frame_scene && scene_on_)
    return;
  if (over_budget(0) &&
      (light_batch_frame_ != frame_ || environment_built_ == frame_ || environment_first_ == frame_ + 1))
    return;
  std::vector<Group*> due;
  for (auto& [fp, g] : groups_)
    if (g.next.stage == Stage::kBuild && g.next.planned && g.next.unrecorded != 0) due.push_back(&g);
  if (due.empty()) return;
  if (over_budget(0)) {
    environment_first_ = frame_ + 1;
    return;
  }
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
        geometries.push_back({soup + uint64_t{n.decode.soup.At(n.bases[m])} * 36, n.triangles[m]});
        triangles += n.triangles[m];
      }
      if (over_budget(triangles)) {
        // A large prefab must still get the first-build exception even under continuous draw work.
        if (light_batch_frame_ == frame_ && environment_built_ != frame_) environment_first_ = frame_ + 1;
        stop = true;
        break;
      }
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
      desc.Inputs =
          accel::BlasInputs(geometries, &descs,
                            settings_.compact ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                                                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION
                                              : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
                            D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
      device5_->GetRaytracingAccelerationStructurePrebuildInfo(&desc.Inputs, &info);
      Range blas, scratch;
      if (info.ResultDataMaxSizeInBytes + CompactReserve() > blas_alloc_.free_bytes() ||
          !blas_alloc_.Allocate(static_cast<uint32_t>(info.ResultDataMaxSizeInBytes), &blas)) {
        NoRoom("BLAS memory", info.ResultDataMaxSizeInBytes, blas_bytes_ - CompactReserve());
        stop = true;
        break;
      }
      if (info.ScratchDataSizeInBytes > scratch_bytes_ ||
          !scratch_alloc_.Allocate(static_cast<uint32_t>(info.ScratchDataSizeInBytes), &scratch)) {
        blas_alloc_.FreeNow(blas);
        ++stats_.no_room;  // the build's scratch: no group holds it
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
        Use(list, survey_, &work->survey, ListWork::State::kUav);
        timing = BeginTiming(list);
      }
      desc.DestAccelerationStructureData = blas_va + blas.offset;
      desc.ScratchAccelerationStructureData = scratch_va + scratch.offset;
      // What it takes compacted, into the slot's record (ProcessBlas reads as many as RecordBlas asked for).
      const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC size = {
          survey_->GetGPUVirtualAddress() + uint64_t{slot} * survey::kRecordStride + kSizesAt +
              8 * slots_[slot].builds.size(),
          D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE};
      const bool sized = settings_.compact && slots_[slot].builds.size() < kMostSizes;
      list4->BuildRaytracingAccelerationStructure(&desc, sized, sized ? &size : nullptr);
      n.blas[p] = blas;
      n.blas_addresses[p] = blas_va + blas.offset;
      n.prefabs[p] = PrefabState::kRecorded;
      --n.unrecorded;
      slots_[slot].builds.push_back({g.fingerprint, n.serial, p});
      slots_[slot].scratch.push_back(scratch);
      ++builds_this_frame_;
      triangles_this_frame_ += triangles;
      environment_built_ = frame_;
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

// A BLAS is built in the room its worst case needs, about twice what it takes. What it takes comes back with its
// build's record (ProcessBlas), and here it is copied into just that, a frame's budget at a time, in use or not. Once
// the GPU has made the copy it stands in for the original (FinishCompactions), whose room is free again after the
// quarantine. Nothing waits for it: until then the original serves. (docs/recon.md, "What our scene takes of the
// video memory")
void Manager::Impl::RecordCompaction(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (!settings_.compact || compacted_frame_ == frame_) return;
  const D3D12_GPU_VIRTUAL_ADDRESS blas_va = blas_->GetGPUVirtualAddress();
  uint32_t slot = kSlots, timing = kNoWord;
  uint64_t bytes = 0;
  ID3D12GraphicsCommandList4* list4 = nullptr;
  bool stop = false;
  const auto take = [&](uint64_t fingerprint, Generation& n) {
    for (uint32_t p = 0; p < n.compact.size() && n.to_compact != 0 && !stop; ++p) {
      if (n.compact[p] == 0) continue;
      Range to;
      if (!blas_alloc_.Allocate(n.compact[p], &to)) {  // later: what waits for room is the builds' to say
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
          blas_alloc_.FreeNow(to);
          stop = true;
          break;
        }
        timing = BeginTiming(list);
      }
      list4->CopyRaytracingAccelerationStructure(blas_va + to.offset, blas_va + n.blas[p].offset,
                                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
      slots_[slot].compactions.push_back({fingerprint, p, n.blas[p], to});
      n.compact[p] = 0;
      --n.to_compact;
      bytes += n.blas[p].bytes;
      stop = slots_[slot].compactions.size() >= kCompactCopies || bytes >= kCompactBytes;
    }
  };
  for (auto& [fp, g] : groups_) {
    if (stop) break;
    take(fp, g.active);
    take(fp, g.next);
  }
  if (slot == kSlots) return;
  list4->Release();
  compute::UavBarrier(list);
  EndTiming(list, work, timing, kBlasBuilds);
  work->records.push_back(slot);
  compacted_frame_ = frame_;
}

// A slot's compacted copies: made (`ran`), each takes its original's place where that still serves, in the generation
// that built it or the one it was handed to; or its list never ran, and they are to be made again.
void Manager::Impl::FinishCompactions(Slot& s, bool ran) {
  for (const Compaction& c : s.compactions) {
    const auto it = groups_.find(c.fingerprint);
    Generation* held = nullptr;
    if (it != groups_.end()) {
      for (Generation* n : {&it->second.active, &it->second.next}) {
        if (c.prefab >= n->blas.size()) continue;
        const Range& r = n->blas[c.prefab];
        if (r.offset == c.from.offset && r.bytes == c.from.bytes && r.taken == c.from.taken) held = n;
      }
    }
    if (held == nullptr || !ran) {
      blas_alloc_.FreeNow(c.to);  // nothing has read it
      if (held != nullptr) {
        held->compact[c.prefab] = c.to.bytes;
        ++held->to_compact;
      }
      continue;
    }
    const uint64_t address = blas_->GetGPUVirtualAddress() + c.to.offset;
    Generation& next = it->second.next;
    if (held != &next && c.prefab < next.prefabs.size() && next.prefabs[c.prefab] == PrefabState::kReuse)
      next.blas_addresses[c.prefab] = address;
    held->blas[c.prefab] = c.to;
    held->blas_addresses[c.prefab] = address;
    blas_alloc_.Free(c.from, frame_);
    ++stats_.blas_compacted;
    stats_.compacted_from += c.from.bytes;
    stats_.compacted_to += c.to.bytes;
  }
  s.compactions.clear();
}

}  // namespace ff7rt::capture
