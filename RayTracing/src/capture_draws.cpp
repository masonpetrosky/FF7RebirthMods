// The characters and props (capture_manager.hpp; docs/plan.md "Stage 1 in game: characters and props" and "Stage 2
// in game"): each list's draws as sections kept with their BLASes, their instances in the list's block of the draw
// ring.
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

namespace ff7rt::capture {
using namespace internal;

// Build 3 (5b), after session 18: what the batches would read through the game's descriptors, staged at the close of
// the list that drew it, where they are this list's (the game draws with descriptors in several heaps, and hands a
// heap's descriptors out again once the lists that used them have run). A character's bone rows (as many as its
// section's view was seen to hold, kMaxBoneRows until then) or a prop's instances' LocalToWorld rows go into a slot of
// the staging ring, stamped with this list's stamp; a masked section's mask, when due, into the mask pool. Draws of
// another view than the list's, and non-casters with no check wanting them, are left as they are (the batch leaves
// them out). Each draw's heap is bound for its pass, as nothing of the game's follows in the list.
void Manager::StageDraws(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (stage_ == nullptr || work->draws.empty()) return;
  if (++stage_stamp_ == 0) ++stage_stamp_;
  const uint32_t stamp = stage_stamp_;
  const uint64_t list_view_key = work->draws.front().view_key;
  const D3D12_GPU_VIRTUAL_ADDRESS stage_va = stage_->GetGPUVirtualAddress();
  ID3D12DescriptorHeap* bound = nullptr;
  const auto bind = [&](ID3D12DescriptorHeap* heap) {
    if (heap == nullptr || heap == bound) return;
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    bound = heap;
  };
  uint32_t copies = 0;
  bool used = false;
  for (DrawRecord& d : work->draws) {
    d.stage = DrawRecord::kNoStage;
    if (d.view_key != list_view_key || (!d.casts && !noncasters_wanted_)) continue;  // the batch leaves it out
    if (d.geometry.index_count / 3 == 0 || (!d.skinned && d.instance_count == 0)) continue;
    const D3D12_GPU_DESCRIPTOR_HANDLE source = d.skinned ? d.geometry.bones : d.scene;
    uint32_t rows = 0, bytes = 0;
    if (d.skinned) {
      const auto known = bone_rows_.find(d.section);
      rows = known != bone_rows_.end() ? known->second : draws::kMaxBoneRows;
      bytes = 16 + 16 * rows;
    } else {
      bytes = 16 + 64 * d.instance_count;
    }
    uint32_t offset = 0;
    if (source.ptr == 0 || !AllocateStage(bytes, &offset)) {
      ++stats_.draws_unstaged;
      continue;
    }
    if (!used) {
      Use(list, stage_, &work->stage, ListWork::State::kUav);
      used = true;
    }
    bind(d.heap);
    d.stage = offset;
    d.stage_rows = rows;
    d.stage_stamp = stamp;
    const draws::Stage stage = {stage_va, offset, rows, stamp};
    if (d.skinned) {
      draws::RecordStageBones(list, d.geometry.bones, stage);
    } else {
      draws::Instances in;
      in.ids = d.ids;
      in.id_stride = d.id_stride;
      in.id_bytes = d.id_bytes;
      in.count = d.instance_count;
      in.scene = d.scene;
      draws::RecordStageScene(list, in, stage);
    }
    ++stats_.draws_staged;
    stats_.stage_bytes += bytes;
    // A masked section's mask, new or due again, for the batches from now on (the slot's bits are read only by records
    // written after it; this list runs before the batch that takes its draws, unless it is late, and then its block is
    // in no scene).
    if (!d.masked || d.geometry.uvs == 0 || d.geometry.uv_stride == 0 || d.mask.ptr == 0) continue;
    auto m = draw_masks_.find(d.section);
    if (m == draw_masks_.end() && draw_masks_.size() < kMaxDrawMasks) {
      Range pool;
      if (mask_alloc_.Allocate(256, &pool)) m = draw_masks_.emplace(d.section, DrawMask{pool.offset / 256, 0}).first;
    }
    if (m == draw_masks_.end()) {
      ++stats_.draw_masks_no_room;
      continue;
    }
    if ((m->second.copied != 0 && frame_ - m->second.copied < kDrawMaskRefresh) || copies >= kDrawMaskCopiesPerList)
      continue;
    m->second.copied = frame_;
    ++copies;
    Use(list, masks_, &work->masks, ListWork::State::kUav);
    draws::RecordCopyMask(list, d.mask, masks_->GetGPUVirtualAddress(), m->second.slot);
    ++stats_.draw_masks_copied;
  }
}

// A slot of `bytes` (16-byte aligned) in the staging ring. The ring wraps no sooner than kStageLapPresents after it
// last did, so a slot is not written again before the batches that read it have run.
bool Manager::AllocateStage(uint32_t bytes, uint32_t* offset) {
  bytes = (bytes + 15) & ~15u;
  if (bytes > kStageBytes) return false;
  if (stage_next_ + bytes > kStageBytes) {
    if (frame_ - stage_lap_ < kStageLapPresents) return false;
    stage_next_ = 0;
    stage_lap_ = frame_;
  }
  *offset = stage_next_;
  stage_next_ += bytes;
  return true;
}

// A list's characters and props processed in the list itself, at its close (its block registered at its submission).
void Manager::ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (work->draws.empty()) return;
  std::vector<DrawRecord> records;
  records.swap(work->draws);
  uint32_t block = 0;
  std::vector<DrawGroup> groups;
  if (!RecordDraws(list, work, records, {}, &block, &groups) || groups.empty()) return;
  work->draw_first = block;
  work->draw_count = groups.front().count;
  work->draw_view_key = records.front().view_key;
  work->draw_view_frame = records.front().view_frame;
}

// Build 3 (5b): a view's draws kept at their lists' closes, in one batch in `list`, from what those closes staged: at
// the view's sun's draw (the lighting list, which runs after every list of the frame submitted before it), for a
// check's own scene, or at a present. Each source list's instances form a block of their own, which joins a scene
// (FillScene) only once that list is submitted: what (2) asks. The records of lists already submitted go first, so a
// character drawn in several lists is taken from one that runs before `list` (whose staging is there by then).
void Manager::RecordKeptDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key, bool submitted_only,
                              uint64_t* kind) {
  const auto k = std::find_if(kept_.begin(), kept_.end(), [&](const KeptDraws& x) { return x.view_key == view_key; });
  if (k == kept_.end()) return;
  const auto submitted = [&](uint64_t serial) {
    const auto kl = kept_lists_.find(serial);
    return kl != kept_lists_.end() && kl->second.submitted != kNoFrame;
  };
  std::vector<size_t> order(k->draws.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_partition(order.begin(), order.end(), [&](size_t i) { return submitted(k->serials[i]); });
  std::vector<DrawRecord> records;
  std::vector<uint64_t> serials;
  records.reserve(order.size());
  serials.reserve(order.size());
  for (const size_t i : order) {
    if (submitted_only && !submitted(k->serials[i])) {  // a list not run before ours: its data may not be there
      ++stats_.draws_kept_dropped;
      continue;
    }
    records.push_back(std::move(k->draws[i]));
    serials.push_back(k->serials[i]);
  }
  kept_.erase(k);
  uint32_t block = 0;
  std::vector<DrawGroup> groups;
  if (!RecordDraws(list, work, records, serials, &block, &groups)) return;
  ++*kind;
  for (const DrawGroup& g : groups) {
    const auto kl = kept_lists_.find(g.serial);
    draw_blocks_.push_back(
        {block + g.first, g.count, view_key, kl != kept_lists_.end() ? kl->second.submitted : kNoFrame, g.serial, frame_});
  }
  if (draw_blocks_.size() > kMaxDrawBlocks)
    draw_blocks_.erase(draw_blocks_.begin(), draw_blocks_.begin() + (draw_blocks_.size() - kMaxDrawBlocks));
}

// At a present: the kept draws of each view whose frame is past (a list of a later frame was submitted, or
// kCheckOwnScenePresents went by) with no scene to take them, in a batch of ours on the queue their lists went to
// (their sections then stay as every frame keeps them, and a check's own scene takes their blocks). A view whose lists
// are not on a queue yet, or whose batch finds our lists still on the GPU, waits for a later present.
void Manager::RecordPresentBatches() {
  for (size_t i = 0; i < kept_.size();) {
    const KeptDraws& k = kept_[i];
    const bool past = (view_frame_known_ && k.view_frame != kNoWord &&
                       static_cast<int32_t>(newest_view_frame_ - k.view_frame) > 0) ||
                      frame_ - k.kept >= kCheckOwnScenePresents;
    ID3D12CommandQueue* queue = nullptr;
    for (const uint64_t s : k.serials) {
      const auto kl = kept_lists_.find(s);
      if (kl != kept_lists_.end() && kl->second.queue != nullptr) {
        queue = kl->second.queue;
        break;
      }
    }
    ID3D12GraphicsCommandList4* list = past && queue != nullptr ? OpenOwnList(&batch_own_, queue) : nullptr;
    if (list == nullptr) {
      ++i;
      continue;
    }
    ListWork work;
    const uint64_t view_key = k.view_key;
    RecordKeptDraws(list, &work, view_key, true, &stats_.batches_present);  // takes kept_[i] out
    if (work.records.empty())
      list->Close();  // nothing recorded
    else
      SubmitOwnList(&batch_own_, queue, &work);
  }
}

// Every frame (stage 2; until then only the check's frame): every character and prop of `records` gets its instances
// in a block of the draw ring, from its section kept across frames (Section): a new one, or one due to be built again,
// gets its geometry (draw_geometry.hlsl, skinned for a character) and a BLAS built now; a character's other frames skin
// it again into its triangles and refit its BLAS in place; a prop's keep it. All of it recorded in `list`, from what
// the records' lists staged at their closes (StageDraws): no descriptor of the game's is read and no heap bound, so
// `list` may be a game's (the sun's draw) or ours. A record not staged is left out. The records of one group
// (`serials`, per record: its list's; empty: one group) are consecutive, and so are their instances: `groups` gets each
// group's share of the block. The scene of a view (RecordScene) takes the blocks of its view. False when nothing was
// recorded.
bool Manager::RecordDraws(ID3D12GraphicsCommandList* list, ListWork* work, const std::vector<DrawRecord>& records,
                          const std::vector<uint64_t>& serials, uint32_t* block_out, std::vector<DrawGroup>* groups) {
  groups->clear();
  if (records.empty()) return false;
  const CpuTimer cpu(&stats_.cpu_ns[kCpuDraws]);
  // The draw's frame and view's occurrences (a reference to use at once: a new view may drop the oldest).
  const auto occurrences = [&](const DrawRecord& d) -> Occurrences& {
    const uint64_t view = d.view_key != 0 ? d.view_key : (frame_ | (1ull << 63));
    for (Occurrences& o : occurrence_views_)
      if (o.view_key == view) return o;
    if (occurrence_views_.size() >= 4) occurrence_views_.erase(occurrence_views_.begin());
    occurrence_views_.push_back({view, {}, {}});
    return occurrence_views_.back();
  };
  // A character's identity in its frame: its Primitive buffer and section (the shadow passes and the base pass draw it
  // up to three times a frame with the same Primitive buffer, docs/recon.md "The sun's shadow passes' draws").
  const auto character = [](const DrawRecord& d) { return (d.primitive * 0x9E3779B97F4A7C15ull) ^ d.section; };
  uint32_t list_instances = 0;
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) return false;
  // This list's record: its counters and timings, and what marks the BLAS builds it records (Section::build_slot).
  const uint32_t slot = AllocateSlot(Purpose::kDraws);
  if (slot == kSlots) {
    stats_.draws_no_room += records.size();
    list4->Release();
    return false;
  }
  // The view of the records (the first's: a pass, or a batch, of one view); records of another view are left out.
  const uint64_t list_view_key = records.front().view_key;
  enum class Work : uint8_t { kKeep, kBuild, kRefit };
  struct Item {
    const DrawRecord* d;
    Section* s;
    uint64_t key = 0;
    Work work = Work::kKeep;
    uint32_t triangles = 0, instance_first = 0;
    uint32_t mask_record = 0;  // masked: its mask's record (its mask copied at a list's close: StageDraws)
    bool prior = false;   // refits or places the section's prior BLAS (its last build's list is not submitted)
    bool opaque = true;   // its BLAS's opacity: its instance's ID names a mesh record when it is not
    bool fresh = false;   // its BLAS range was allocated in this list (never used by the GPU yet)
    uint64_t taken = 0;   // a character: its identity in the frame's taken set (character())
    Range scratch;
    std::vector<accel::SoupGeometry> geometries;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  };
  std::vector<Item> items;
  items.reserve(records.size());
  const D3D12_GPU_VIRTUAL_ADDRESS soup_va = soup_->GetGPUVirtualAddress(), blas_va = blas_->GetGPUVirtualAddress();
  for (const DrawRecord& d : records) {
    const uint32_t triangles = d.geometry.index_count / 3;
    const uint32_t instances = d.skinned ? 1 : d.instance_count;
    if (triangles == 0 || instances == 0) continue;
    if (d.view_key != list_view_key) {
      ++stats_.draws_other_view;
      continue;
    }
    stats_.draws_shadow += d.shadow;
    if (!d.casts && !noncasters_wanted_) {  // casts nothing in the game, and no check wants it
      ++stats_.draws_noncasting_left_out;
      continue;
    }
    if (d.stage == DrawRecord::kNoStage) continue;  // nothing staged for it at its list's close (counted there)
    // A character already taken in this frame (another list's draw of it, in a shadow pass or the base pass): the first
    // stands for the others (its instance, its BLAS refit once).
    if (d.skinned && d.primitive != 0 && occurrences(d).taken.count(character(d)) != 0) {
      ++stats_.draws_repeated;
      continue;
    }
    if (list_instances + instances > kMaxDrawInstances) {
      ++stats_.draws_no_room;
      continue;
    }
    Item it;
    it.d = &d;
    it.triangles = triangles;
    // A masked section's mask: its pool slot, once a list's close copied it there (StageDraws); until then opaque.
    if (d.masked && d.geometry.uvs != 0 && d.geometry.uv_stride != 0) {
      const auto m = draw_masks_.find(d.section);
      if (m != draw_masks_.end() && m->second.copied != 0)
        it.mask_record = 0xC0000000u | (draws::kMaskGrid - 1) << 21 | (draws::kMaskGrid - 1) << 12 |
                         (m->second.slot & 0xFFFu);
    }
    // Its section.
    uint64_t key = d.section;
    if (d.skinned) {
      const uint32_t before = occurrences(d).counts[d.section]++;
      key = (d.section ^ (0x9E3779B97F4A7C15ull * (uint64_t{before} + 1))) * 0xBF58476D1CE4E5B9ull;
    }
    Section& s = sections_[key];
    s.last = draw_frames_;
    s.caster = d.casts;
    if (!d.casts) s.last_check = check_serial_;
    // A masked section's mesh record (alpha.hlsli), one for as long as the section is kept.
    if (it.mask_record != 0 && s.record.bytes == 0 && !records_alloc_.Allocate(8, &s.record)) {
      ++stats_.draw_masks_no_room;
      it.mask_record = 0;
    }
    const bool opaque = it.mask_record == 0;
    const bool changed = s.built == 0 || s.triangles != triangles || s.skinned != d.skinned || s.opaque != opaque;
    const bool due = s.uses >= s.rebuild_after;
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
        s.rebuild_after = static_cast<uint32_t>(period + (s.built == 0 ? (key >> 17) % period : 0));
        s.uses = 0;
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
    it.instance_first = list_instances;
    list_instances += instances;
    if (d.skinned && d.primitive != 0) {
      it.taken = character(d);
      occurrences(d).taken.insert(it.taken);
    }
    if (it.work != Work::kBuild) ++s.uses;  // a frame it was taken in (refit or placed), toward its next build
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
  if (items.empty() || ring_full ||
      (geometry_items != 0 && !work_alloc_.Allocate(draws::kCounterBytes * geometry_items, &counters))) {
    for (Item& it : items) {
      scratch_alloc_.FreeNow(it.scratch);
      if (it.work == Work::kBuild) UndoBuild(*it.s, it.fresh);  // its BLAS was not built: built again next time
      if (it.taken != 0) occurrences(*it.d).taken.erase(it.taken);  // another list's draw of it may stand in
    }
    slots_[slot].state = SlotState::kFree;
    stats_.draws_no_room += items.size();
    list4->Release();
    return false;
  }
  for (Item& it : items) it.inputs.pGeometryDescs = it.descs.data();  // the items moved
  const uint32_t timing = BeginTiming(list);
  // The geometry: counters cleared, then a pass per section, a character's from its staged bones.
  Use(list, work_, &work->work, ListWork::State::kUav);
  Use(list, soup_, &work->soup, ListWork::State::kUav);
  Use(list, stage_, &work->stage, ListWork::State::kRead);
  const D3D12_GPU_VIRTUAL_ADDRESS work_va = work_->GetGPUVirtualAddress(), stage_va = stage_->GetGPUVirtualAddress();
  if (geometry_items != 0) {
    draws::RecordClearCounters(list, work_va, counters.offset, draws::kCounterBytes / 4 * geometry_items);
    compute::UavBarrier(list);
  }
  uint32_t counter = 0;
  slots_[slot].bone_sections.clear();
  for (const Item& it : items) {
    if (it.work == Work::kKeep) continue;
    draws::Outputs out;
    out.soup = soup_va;
    if (it.mask_record != 0) {
      Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
      out.soup_uv = soup_uv_->GetGPUVirtualAddress();
    }
    out.soup_first = it.s->soup.offset;
    out.soup_triangles = soup_triangles_;
    out.counters = work_va;
    out.counters_offset = counters.offset + draws::kCounterBytes * counter++;
    const draws::Stage staged = {stage_va, it.d->stage, it.d->stage_rows, it.d->stage_stamp};
    draws::RecordGeometry(list, it.d->geometry, out, staged, it.work == Work::kBuild);
    slots_[slot].bone_sections.push_back(it.d->skinned ? it.d->section : 0);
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
  // The instances, in this block: a group's consecutive (its records were).
  Use(list, draw_instances_, &work->draw_instances, ListWork::State::kUav);
  draw_ring_next_ = block + list_instances;
  *block_out = block;
  for (const Item& it : items) {
    const size_t index = static_cast<size_t>(it.d - records.data());
    const uint64_t serial = serials.empty() ? 0 : serials[index];
    const uint32_t instances = it.d->skinned ? 1 : it.d->instance_count;
    if (groups->empty() || groups->back().serial != serial) groups->push_back({serial, it.instance_first, 0});
    groups->back().count += instances;
  }
  uint64_t triangles = 0;
  for (const Item& it : items) {
    const DrawRecord& d = *it.d;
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
      in.count = d.instance_count;
      draws::RecordPropInstances(list, in, {stage_va, d.stage, 0, d.stage_stamp});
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
    AddBulk(slot, Bulk::What::kDrawCounters, 0, 0, {counters.offset, draws::kCounterBytes * geometry_items});
    work_alloc_.Free(counters, frame_);
  }
  slots_[slot].check_groups = static_cast<uint32_t>(items.size());
  for (const Item& it : items)
    if (it.work == Work::kBuild) slots_[slot].sections.push_back(it.key);  // undone if the list never runs
  work->records.push_back(slot);
  stats_.draws += items.size();
  stats_.draw_geometry += geometry_items;
  stats_.draw_triangles += triangles;
  return true;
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

// Sections not drawn in the last kSectionUnseenFrames frames whose draws were processed (draw_frames_), or, for one the
// game does not cast with (drawn for checks alone), in the last kNonCasterUnseenChecks checks: their triangles, BLAS
// and record freed (after the quarantine).
void Manager::DropSections() {
  for (auto it = sections_.begin(); it != sections_.end();) {
    Section& s = it->second;
    const bool seen = s.caster ? draw_frames_ - s.last <= kSectionUnseenFrames
                               : check_serial_ - s.last_check <= kNonCasterUnseenChecks;
    if (seen) {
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

}  // namespace ff7rt::capture
