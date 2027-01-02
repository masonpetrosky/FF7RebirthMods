// Command list recording, draw retention, submission and reset.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "capture/capture_manager.hpp"
#include "geometry/foliage_pose.hpp"
#include "geometry/wind_probe.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Our own command lists at a present, and a list's readbacks

bool Manager::Impl::EnsureFence(ID3D12CommandQueue* queue, Queue& q) {
  return q.fence || (!Fail(Fault::CreateFence, queue) &&
                     SUCCEEDED(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&q.fence))));
}

uint64_t Manager::Impl::Completed(ID3D12CommandQueue* queue, Queue& q) {
  return Fail(Fault::Removed, queue) ? UINT64_MAX : q.fence->GetCompletedValue();
}

void Manager::Impl::ReadFrequency(ID3D12CommandQueue* queue, Queue& q) {
  if (!q.frequency && (Fail(Fault::Frequency, queue) || FAILED(queue->GetTimestampFrequency(&q.frequency))))
    q.frequency = 0;
}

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
  if (FAILED(own->list->Close()) || Fail(Fault::InitialClose)) {
    *error = "our command list could not be closed";
    return false;
  }
  return true;
}

void Manager::Impl::ReleaseOwnList(OwnList* own) {
  compute::Release(own->list);
  for (ID3D12CommandAllocator* allocator : own->allocators) compute::Release(allocator);
  *own = OwnList{};
}

ID3D12GraphicsCommandList4* Manager::Impl::OpenOwnList(OwnList* own, ID3D12CommandQueue* queue) {
  if (!queue) return nullptr;
  const uint32_t a = own->next;
  if (own->queues[a] != nullptr) {  // its last list still on the GPU
    const auto q = queues_.find(own->queues[a]);
    if (q == queues_.end() || !q->second.fence) return nullptr;
    const auto value = Completed(own->queues[a], q->second);
    if (value == UINT64_MAX || value < own->values[a]) return nullptr;
  }
  Queue& q = queues_[queue];
  ReadFrequency(queue, q);
  if (!EnsureFence(queue, q) || Fail(Fault::AllocatorReset, queue) || FAILED(own->allocators[a]->Reset()))
    return nullptr;
  if (!own->list) {
    // A failed Close permanently invalidates the list. Keep its allocators and
    // their outstanding fence values while replacing just the failed object.
    if (FAILED(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, own->allocators[a], nullptr,
                                          IID_PPV_ARGS(&own->list))))
      return nullptr;
  } else if (Fail(Fault::ListReset, queue) || FAILED(own->list->Reset(own->allocators[a], nullptr))) {
    compute::Release(own->list);
    own->list = nullptr;
    return nullptr;
  }
  gpu_crash::TheCrumbs(own->list).Begin(own->list);
  return own->list;
}

bool Manager::Impl::SubmitOwnList(OwnList* own, ID3D12CommandQueue* queue, ListWork* work) {
  gpu_crash::Mark(own->list, gpu_crash::Marker::kCloseReadbacks);
  RecordReadbacks(own->list, work);
  ReturnToCommon(own->list, work);
  if (!gpu_crash::CloseForSubmit(own->list) || Fail(Fault::Close, queue)) {
    compute::Release(own->list);
    own->list = nullptr;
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
  q.own_pending = true;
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
    if (foliage_stage_ && foliage_ready_ != 15 && !shadow && !out.owned_uv && base.foliage[0].ptr &&
        base.foliage[1].ptr && base.foliage[2].ptr && base.foliage[3].ptr &&
        (((foliage_ready_ & 7) != 7 && groups_.find(0x4f0fe1a4038b8541ull) != groups_.end()) ||
         (!(foliage_ready_ & 8) && groups_.find(0x8d592a035471e927ull) != groups_.end()))) {
      foliage::Stage(list, foliage_stage_root_, foliage_stage_, foliage_publish_, base.foliage,
                     out.survey + out.survey_offset, out.arena + foliage_cache_.offset, foliage_ready_);
      s.staged_foliage = true;
    }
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
    Track(work, slot);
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
  if (readback_bytes_ == nullptr || Stale(*work)) return;
  work->epoch = epoch_;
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
        Track(work, read_slot);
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

void Manager::Impl::AtExecute(ID3D12CommandQueue* queue, ListWork* work, Submission* pending) {
  std::lock_guard lock(mutex_);
  const CpuTimer cpu(&stats_.cpu_ns[kCpuSubmit]);
  if (!queue || !readback_bytes_ || Stale(*work)) return;
  if (pending->queue) {
    if (pending->epoch == epoch_) return;
    pending->records.clear();
    pending->staged = {};
  }
  pending->queue = queue;
  pending->epoch = epoch_;
  ++preparing_;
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
  for (const auto slot : work->records) SubmitMeshletList(slot);
  pending->staged = std::move(work->staged);
  pending->records.swap(work->records);
  pending->check_sampled = work->check_sampled;
  work->Clear();
}

void Manager::Impl::FinishExecute(ID3D12CommandQueue* queue, Submission* pending) {
  std::lock_guard lock(mutex_);
  if (!pending->queue || pending->queue != queue) return;
  pending->queue = nullptr;
  if (pending->epoch != epoch_) {
    pending->records.clear();
    pending->staged = {};
    pending->check_sampled = false;
    return;
  }
  --preparing_;
  if (pending->check_sampled && pending_check_.sampled) {
    pending_check_.queue = queue;
    pending_check_.submitted_frame = frame_;
  }
  pending->check_sampled = false;
  for (const auto& [key, copy] : pending->staged.masks) {
    const auto it = draw_masks_.find(key);
    if (it != draw_masks_.end() && it->second.slot == copy.slot) it->second.copied = copy.frame;
  }
  for (const auto& [key, uv] : pending->staged.uvs) staged_uvs_[key] = uv;
  pending->staged = {};
  if (pending->records.empty()) return;
  Queue& q = queues_[queue];
  ReadFrequency(queue, q);
  for (const auto slot : pending->records) {
    auto& record = slots_[slot];
    if (record.views && settings_.inspect_views) settings_.inspect_views->Submit(*record.views);
    if (record.views && settings_.wind_views) settings_.wind_views->Submit(*record.views);
    if (record.upload_bank < published_uploads_.size() && !published_uploads_[record.upload_bank])
      published_uploads_[record.upload_bank] = record.use;
    record.state = SlotState::kSubmitted;
    record.queue = queue;
    record.submit_order = next_submit_order_++;
    q.submitted.push_back(slot);
  }
  pending->records.clear();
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
  if (Stale(*work)) work->Clear();
  else ResetLocked(work);
}

// The work of a list that will not run (reset or destroyed without being submitted, or our own list
// that failed): its records freed, and what it would have done planned again.
void Manager::Impl::ResetLocked(ListWork* work) {
  section_resets_.insert(section_resets_.begin(), work->resets.begin(), work->resets.end());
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
        UndoBuild(it->second, it->second.prior.bytes != 0);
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

}  // namespace ff7rt::capture
