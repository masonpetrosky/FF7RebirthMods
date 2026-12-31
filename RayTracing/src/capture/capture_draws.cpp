// The characters and props (capture_manager.hpp; docs/plan.md "Stage 1 in game: characters and props" and "Stage 2
// in game"): each list's draws as sections kept with their BLASes, their instances in the list's block of the draw
// ring.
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

// Build 3 (5b), after session 18: what the batches would read through the game's descriptors, staged at the close of
// the list that drew it, where they are this list's (the game draws with descriptors in several heaps, and hands a
// heap's descriptors out again once the lists that used them have run). Split into StageDrawsPrep (under mutex_:
// deduplicates repeated characters, allocates staging slots, plans mask copies) and StageDrawsRecord (unlocked:
// records the batched compute dispatches on this thread's private command list without stalling other worker threads).
void Manager::Impl::StageDrawsPrep(ListWork* work) {
  work->stage_masks.clear();
  work->stage_uvs.clear();
  if (stage_ == nullptr || work->draws.empty()) return;
  if (++stage_stamp_ == 0) ++stage_stamp_;
  const uint32_t stamp = stage_stamp_;
  const uint64_t list_view_key = work->draws.front().view_key;
  const KeptDraws* kept_view = nullptr;
  for (const KeptDraws& k : kept_)
    if (k.view_key == list_view_key) {
      kept_view = &k;
      break;
    }
  const Occurrences* occ_view = nullptr;
  if (list_view_key != 0) {
    for (const Occurrences& o : occurrence_views_)
      if (o.view_key == list_view_key) {
        occ_view = &o;
        break;
      }
  }
  stage_seen_.Clear();
  uint32_t copies = 0;
  // Last staged skinned slot in this list: consecutive draws sharing exact (bones, primitive, view, rows) share it.
  uint64_t last_bones = 0, last_prim = 0, last_view = 0;
  uint32_t last_stage = DrawRecord::kNoStage, last_rows = 0;
  size_t out = 0;
  for (size_t i = 0; i < work->draws.size(); ++i) {
    DrawRecord& d = work->draws[i];
    d.stage = DrawRecord::kNoStage;
    d.stage_reused = false;
    if (d.view_key != list_view_key) {
      ++stats_.draws_other_view;
      continue;
    }
    if (!TakesDraw(d.casts, d.skinned)) {
      ++stats_.draws_noncasting_left_out;
      continue;
    }
    if (d.geometry.index_count / 3 == 0 || (!d.skinned && d.instance_count == 0)) continue;
    if (d.skinned && d.body) bodies_[d.section] = draw_frames_;
    if (!d.shadow) {
      if (d.one_sided) one_sided_[d.section] = draw_frames_;
      else one_sided_.erase(d.section);
    }
    // Plan a masked section's mask copy before dropping repeated character draws so no first-frame mask is missed.
    if (d.masked) {
      // Only the base pass identifies hair. A shadow draw can arrive first, with the same mask and no model.
      // Keep the single slot if the pool has no room for coverage, and try again on a later base draw.
      const bool hair = d.skinned && d.cut == DrawRecord::Cut::kHair && !d.strands.there();
      const uint32_t slots = d.strands.there() ? draws::kStrandsSlots : hair ? draws::kHairMaskSlots : 1;
      Range pool;
      auto m = draw_masks_.find(d.MaskKey());
      if (m == draw_masks_.end()) {
        if (draw_masks_.size() < kMaxDrawMasks &&
            (mask_alloc_.Allocate(256 * slots, &pool) || (hair && mask_alloc_.Allocate(256, &pool))))
          m = draw_masks_.emplace(d.MaskKey(), DrawMask{pool.offset / 256, pool.bytes / 256, 0, draw_frames_}).first;
      } else if (m->second.slots == 1 && slots > 1 && copies < kDrawMaskCopiesPerList &&
                 mask_alloc_.Allocate(256 * slots, &pool)) {  // the first draw that names its strands or hair
        mask_alloc_.Free({m->second.slot * 256, 256 * m->second.slots}, frame_);
        m->second.slot = pool.offset / 256;
        m->second.slots = slots;
        m->second.copied = 0;  // copied right here
        m->second.judged = 0;
      }
      if (m == draw_masks_.end()) {
        ++stats_.draw_masks_no_room;
      } else {
        DrawMask& mask = m->second;
        mask.last = draw_frames_;
        if (d.cut != DrawRecord::Cut::kUnsaid) mask.clothes = d.cut == DrawRecord::Cut::kOther;
        // (Copied from a draw that names all of its textures.)
        if (!work->staged.masks.contains(d.MaskKey()) &&
            (mask.copied == 0 || frame_ - mask.copied >= kDrawMaskRefresh) &&
            (mask.slots == 1 || mask.slots == slots) && copies < kDrawMaskCopiesPerList) {
          work->staged.masks[d.MaskKey()] = {mask.slot, frame_};
          const bool coverage = mask.slots == draws::kHairMaskSlots;
          const uint32_t textures = coverage ? 1 : mask.slots;  // one dispatch reads the texture once for both forms
          copies += textures;
          work->stage_masks.push_back({d.heap, d.mask, mask.slot, coverage});
          if (mask.slots == draws::kStrandsSlots) {
            mask.strands_at = d.strands.at;
            work->stage_masks.push_back({d.heap, d.strands.where, mask.slot + 1});
            work->stage_masks.push_back({d.heap, d.strands.atlas, mask.slot + 2});
          }
          stats_.draw_masks_copied += textures;
        }
        if (d.uv_fetch.buffer.ptr != 0 && (mask.copied != 0 || work->staged.masks.contains(d.MaskKey())))
          StagePropUvs(work, d, stamp);
      }
    }
    // Skip duplicate character draws already staged earlier in this list, in an already-submitted list of this view,
    // or already taken by an earlier batch of this view (avoids redundant StageBones dispatches and staging VRAM).
    if (d.skinned && d.primitive != 0) {
      const uint64_t ck = d.CharacterKey();
      if (stage_seen_.Contains(ck) || (kept_view != nullptr && kept_view->submitted_characters.Contains(ck)) ||
          (occ_view != nullptr && occ_view->taken.Contains(ck))) {
        ++stats_.draws_repeated;
        continue;
      }
    }
    const D3D12_GPU_DESCRIPTOR_HANDLE source = d.skinned ? d.geometry.bones : d.scene;
    uint32_t rows = 0, bytes = 0;
    if (d.skinned) {
      const auto known = bone_rows_.find(d.section);
      rows = known != bone_rows_.end() ? known->second : draws::kMaxBoneRows;
      bytes = draws::CharacterSlotBytes(rows);
    } else {
      bytes = draws::PropSlotBytes(d.instance_count);
    }
    if (source.ptr == 0 || d.view == 0) {
      ++stats_.draws_unstaged;
      continue;
    }
    if (d.skinned && last_stage != DrawRecord::kNoStage && d.geometry.bones.ptr == last_bones &&
        d.primitive == last_prim && d.view == last_view && rows == last_rows) {
      d.stage = last_stage;
      d.stage_rows = rows;
      d.stage_stamp = stamp;
      d.stage_reused = true;
    } else {
      uint32_t offset = 0;
      if (!AllocateStage(work, bytes, &offset)) {
        ++stats_.draws_unstaged;
        continue;
      }
      d.stage = offset;
      d.stage_rows = rows;
      d.stage_stamp = stamp;
      ++stats_.draws_staged;
      stats_.stage_bytes += bytes;
      if (d.skinned) {
        last_bones = d.geometry.bones.ptr;
        last_prim = d.primitive;
        last_view = d.view;
        last_stage = offset;
        last_rows = rows;
      }
    }
    if (d.skinned && d.primitive != 0) stage_seen_.Insert(d.CharacterKey());
    if (!d.skinned && places_wanted_.load(std::memory_order_relaxed) && places_wanted_.exchange(false)) {
      work->places_from = {d.heap, d.scene};
      places_frame_ = frame_;
    }
    if (out != i) work->draws[out] = d;
    ++out;
  }
  work->draws.resize(out);
}

// Plans the copy of a cut-out prop's UVs, once its mask is there: when its section has none in its soup, or is due to
// be built again (the game's buffer range may hold another mesh by then), and none were copied just before.
void Manager::Impl::StagePropUvs(ListWork* work, const DrawRecord& d, uint32_t stamp) {
  const uint32_t triangles = d.geometry.index_count / 3;
  const auto s = sections_.find(d.section);
  const bool have = s != sections_.end() && s->second.built != 0 && s->second.uv_triangles == triangles;
  if (have && s->second.uses < s->second.rebuild_after) return;
  if (work->staged.uvs.contains(d.section)) return;
  if (StagedUvsOf(d.section, triangles, kDrawBlockPresents / 2) != nullptr) return;
  const uint32_t bytes = draws::UvSlotBytes(triangles);
  uint32_t offset = 0;
  if ((uv_bytes_this_frame_ != 0 && uv_bytes_this_frame_ + bytes > kUvBytesPerPresent) ||
      !AllocateStage(work, bytes, &offset))
    return;  // tried again at its next draw
  uv_bytes_this_frame_ += bytes;
  work->staged.uvs[d.section] = {offset, stamp, triangles, frame_};
  work->stage_uvs.push_back({d.heap, d.uv_fetch, d.geometry, offset, stamp});
  ++stats_.prop_uvs_staged;
  stats_.stage_bytes += bytes;
}

void Manager::Impl::StageDrawsRecord(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12Resource* stage_res,
                                     ID3D12Resource* masks_res, ID3D12Resource* places_res,
                                     ID3D12DescriptorHeap* bound) {
  if (stage_res == nullptr || (work->draws.empty() && work->stage_masks.empty() && work->stage_uvs.empty())) return;
  const D3D12_GPU_VIRTUAL_ADDRESS stage_va = stage_res->GetGPUVirtualAddress();
  const auto bind = [&](ID3D12DescriptorHeap* heap) {
    if (heap == nullptr || heap == bound) return;
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    bound = heap;
  };
  draws::StageBatch batch;
  bool used_stage = false;
  for (const DrawRecord& d : work->draws) {
    if (d.stage == DrawRecord::kNoStage || d.stage_reused) continue;
    if (!used_stage) {
      Use(list, stage_res, &work->stage, ListWork::State::kUav);
      used_stage = true;
    }
    bind(d.heap);
    const draws::Stage stage = {stage_va, d.stage, d.stage_rows, d.stage_stamp};
    if (d.skinned) {
      draws::RecordStageBonesBatched(list, &batch, d.geometry.bones, d.primitive, d.view, stage);
    } else {
      draws::SceneDraw in;
      in.view = d.view;
      in.ids = d.ids;
      in.id_stride = d.id_stride;
      in.id_bytes = d.id_bytes;
      in.count = d.instance_count;
      in.scene = d.scene;
      draws::RecordStageSceneBatched(list, &batch, in, stage);
    }
  }
  if (work->places_from.heap != nullptr && places_res != nullptr) {
    Use(list, places_res, &work->places, ListWork::State::kUav);
    bind(work->places_from.heap);
    draws::RecordScenePlacesBatched(list, &batch, work->places_from.scene, places_res->GetGPUVirtualAddress());
    work->places_from = {};
  }
  if (!work->stage_uvs.empty()) {
    if (!used_stage) Use(list, stage_res, &work->stage, ListWork::State::kUav);
    for (const ListWork::StageUvs& u : work->stage_uvs) {
      bind(u.heap);
      draws::RecordStageUvsBatched(list, &batch, u.fetch, u.geometry, {stage_va, u.offset, 0, u.stamp});
    }
    work->stage_uvs.clear();
  }
  if (!work->stage_masks.empty() && masks_res != nullptr) {
    Use(list, masks_res, &work->masks, ListWork::State::kUav);
    const D3D12_GPU_VIRTUAL_ADDRESS masks_va = masks_res->GetGPUVirtualAddress();
    for (const ListWork::StageMask& sm : work->stage_masks) {
      bind(sm.heap);
      draws::RecordCopyMaskBatched(list, &batch, sm.mask, masks_va, sm.slot, sm.hair);
    }
    work->stage_masks.clear();
  }
}

// A slot of `bytes` (16-byte aligned) in the staging ring. The ring wraps no sooner than kStageLapPresents after it
// last did, so a slot is not written again before the batches that read it have run.
bool Manager::Impl::AllocateStage(ListWork* work, uint32_t bytes, uint32_t* offset) {
  bytes = (bytes + 15) & ~15u;
  if (bytes > kStageBytes) return false;
  if (stage_next_ + bytes > kStageBytes) {
    if (frame_ - stage_lap_ < kStageLapPresents) return false;
    stage_checked_ = 0;
    stage_next_ = 0;
    stage_lap_ = frame_;
  }
  // Check each page once per lap, before its first overwrite. Draws retained for
  // a future batch still need their staging bytes after their writer retires.
  if (!bytes) return false;
  const auto last = (stage_next_ + bytes - 1) / Slot::kPage;
  while (stage_checked_ <= last) {
    const auto written = stage_written_[stage_checked_];
    if (written && frame_ - written <= kDrawBlockPresents) return false;
    for (const auto& owner : slots_)
      if (owner.state != SlotState::kFree && owner.stage_pages.test(stage_checked_)) return false;
    ++stage_checked_;
  }
  if (work->records.empty()) {
    const auto owner = AllocateSlot(Purpose::kScene);
    if (owner == kSlots) return false;
    work->records.push_back(owner);
  }
  slots_[work->records.front()].PinStage(stage_next_, bytes);
  for (auto page = stage_next_ / Slot::kPage; page <= last; ++page) stage_written_[page] = frame_;
  *offset = stage_next_;
  stage_next_ += bytes;
  return true;
}

// A piece of `bytes` (256-byte aligned) of the batches' upload ring, under the staging ring's rule.
bool Manager::Impl::AllocateBatchUpload(uint32_t bytes, uint32_t* offset) {
  bytes = (bytes + 255) & ~255u;
  if (bytes > kBatchUploadBytes) return false;
  if (batch_upload_next_ + bytes > kBatchUploadBytes) {
    if (frame_ - batch_upload_lap_ < kStageLapPresents) return false;
    batch_upload_next_ = 0;
    batch_upload_lap_ = frame_;
  }
  for (const auto& slot : slots_) {
    if (slot.state != SlotState::kFree && slot.batch_bytes &&
        batch_upload_next_ < slot.batch_offset + slot.batch_bytes && slot.batch_offset < batch_upload_next_ + bytes)
      return false;
  }
  *offset = batch_upload_next_;
  batch_upload_next_ += bytes;
  return true;
}

void Manager::Impl::KeepOwnDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key,
                                 ID3D12DescriptorHeap* bound_heap) {
  if (bound_heap == nullptr || stage_ == nullptr || work->light_serial != 0 || work->draws.empty()) return;
  // The draws staged here: the view's, through the heap bound here. The rest wait for the close, as before.
  std::vector<DrawRecord>& rest = light_rest_;
  rest.clear();
  size_t out = 0;
  for (size_t i = 0; i < work->draws.size(); ++i) {
    DrawRecord& d = work->draws[i];
    if (d.view_key == view_key && d.heap == bound_heap) {
      if (out != i) work->draws[out] = std::move(d);
      ++out;
    } else {
      stats_.draws_other_heap += d.view_key == view_key;
      rest.push_back(std::move(d));
    }
  }
  work->draws.resize(out);
  if (!work->draws.empty()) {
    StageDrawsPrep(work);
    StageDrawsRecord(list, work, stage_, masks_, places_, bound_heap);
    if (!work->draws.empty()) {  // (none: every one a character an earlier list of the view staged)
      KeepDraws(work, true);
      ++stats_.draw_lists_at_light;
    }
  }
  work->stage_masks.clear();
  work->stage_uvs.clear();
  work->draws.insert(work->draws.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
  rest.clear();
}

// A list's characters and props processed in the list itself, at its close (its block registered at its submission).
void Manager::Impl::ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work) {
  if (work->draws.empty()) return;
  std::vector<DrawRecord> records;
  records.swap(work->draws);
  uint32_t block = 0;
  std::vector<DrawGroup> groups;
  if (!RecordDraws(list, work, records, {}, &block, &groups, kPathInPlace) || groups.empty()) return;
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
void Manager::Impl::RecordKeptDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key,
                                    bool submitted_only, uint64_t* kind) {
  const auto k = std::find_if(kept_.begin(), kept_.end(), [&](const KeptDraws& x) { return x.view_key == view_key; });
  if (k == kept_.end()) return;
  // Whether a serial's list is submitted; a list's draws are consecutive, so the last answer is kept.
  uint64_t last_serial = 0;
  bool last_submitted = false;
  const auto submitted = [&](uint64_t serial) {
    if (serial != last_serial || serial == 0) {
      const auto kl = kept_lists_.find(serial);
      last_serial = serial;
      last_submitted = kl != kept_lists_.end() && kl->second.submitted != kNoFrame;
    }
    return last_submitted;
  };
  // The submitted lists' draws first, each part in its order (build 3 (5f): two passes over kept vectors, where
  // std::stable_partition took a buffer every call).
  std::vector<size_t>& order = batch_order_;
  order.clear();
  for (size_t i = 0; i < k->draws.size(); ++i)
    if (submitted(k->serials[i])) order.push_back(i);
  for (size_t i = 0; i < k->draws.size(); ++i)
    if (!submitted(k->serials[i])) order.push_back(i);
  std::vector<DrawRecord>& records = batch_records_;
  std::vector<uint64_t>& serials = batch_serials_;
  records.clear();
  serials.clear();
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
  RecycleKept(*k);
  kept_.erase(k);
  uint32_t block = 0;
  std::vector<DrawGroup>& groups = batch_groups_;
  const DrawPath path = kind == &stats_.batches_sun       ? kPathSun
                        : kind == &stats_.batches_present ? kPathPresent
                                                          : kPathCheck;
  if (!RecordDraws(list, work, records, serials, &block, &groups, path)) return;
  ++*kind;
  for (const DrawGroup& g : groups) {
    const auto kl = kept_lists_.find(g.serial);
    draw_blocks_.push_back({block + g.first, g.count, view_key,
                            kl != kept_lists_.end() ? kl->second.submitted : kNoFrame, g.serial, frame_});
  }
  if (draw_blocks_.size() > kMaxDrawBlocks)
    draw_blocks_.erase(draw_blocks_.begin(), draw_blocks_.begin() + (draw_blocks_.size() - kMaxDrawBlocks));
}

// At a present: the kept draws of each view whose frame is past (a list of a later frame was submitted, or
// kCheckOwnScenePresents went by) with no scene to take them, in a batch of ours on the queue their lists went to
// (their sections then stay as every frame keeps them, and a check's own scene takes their blocks). A view whose lists
// are not on a queue yet, or whose batch finds our lists still on the GPU, waits for a later present.
void Manager::Impl::RecordPresentBatches() {
  for (size_t i = 0; i < kept_.size();) {
    const KeptDraws& k = kept_[i];
    const bool past =
        (view_frame_known_ && k.view_frame != kNoWord && static_cast<int32_t>(newest_view_frame_ - k.view_frame) > 0) ||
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
    if (work.records.empty()) gpu_crash::CloseUnused(list);
    else SubmitOwnList(&batch_own_, queue, &work);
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
bool Manager::Impl::RecordDraws(ID3D12GraphicsCommandList* list, ListWork* work, const std::vector<DrawRecord>& records,
                                const std::vector<uint64_t>& serials, uint32_t* block_out,
                                std::vector<DrawGroup>* groups, DrawPath path) {
  groups->clear();
  if (records.empty()) return false;
  const CpuTimer cpu(&stats_.cpu_ns[kCpuDraws]);
  // The draw's frame and view's occurrences (a reference to use at once: a new view may drop the oldest).
  const auto occurrences = [&](const DrawRecord& d) -> Occurrences& {
    const uint64_t view = d.view_key != 0 ? d.view_key : (frame_ | (1ull << 63));
    for (Occurrences& o : occurrence_views_)
      if (o.view_key == view) return o;
    if (occurrence_views_.size() < kOccurrenceViews) {
      occurrence_views_.emplace_back();
    } else {  // the oldest's tables, emptied, at the back
      std::rotate(occurrence_views_.begin(), occurrence_views_.begin() + 1, occurrence_views_.end());
      occurrence_views_.back().counts.Clear();
      occurrence_views_.back().taken.Clear();
    }
    occurrence_views_.back().view_key = view;
    return occurrence_views_.back();
  };
  ID3D12GraphicsCommandList4* list4 = nullptr;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) return false;
  // This list's record: its counters and timings, and what marks the BLAS builds it records (Section::build_slot).
  const uint32_t slot = AllocateSlot(Purpose::kDraws);
  if (slot == kSlots) {
    stats_.draws_no_room += records.size();
    list4->Release();
    return false;
  }
  Occurrences& occ = occurrences(records.front());
  using Work = DrawWork;
  using Item = DrawItem;  // its `taken`: d.CharacterKey()
  using Member = DrawMember;
  std::vector<Item>& items = draw_items_;  // build 3 (5f): their storage kept between calls
  std::vector<Member>& members = draw_members_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>& geometries = draw_geometries_;
  const D3D12_GPU_VIRTUAL_ADDRESS soup_va = soup_->GetGPUVirtualAddress(), blas_va = blas_->GetGPUVirtualAddress();
  // Plan in reusable storage. Compact once before binding geometry pointers for recording.
  GroupDraws(work->staged, records, serials, occ);
  const auto before_batch = builds_;
  PlanCharacters(occ, slot);
  ScheduleCharacters(slot, soup_va);
  ScheduleSections(occ, slot, soup_va);

  // 3. The items taken, in order, their instances in this list's block; the characters' BLAS inputs pointed at their
  // geometries, which stay put from here on.
  size_t taken = 0;
  uint32_t list_instances = 0;
  uint32_t record_entries = 0;
  for (size_t k = 0; k < items.size(); ++k) {
    Item& it = items[k];
    if (it.skip) continue;
    it.instance_first = list_instances;
    list_instances += it.c != nullptr ? 1 : it.d->skinned ? 1 : it.d->instance_count;
    if (it.c != nullptr && it.c->records.bytes >= 8 * it.geometry_count) record_entries += it.geometry_count;
    if (taken != k) items[taken] = std::move(it);
    ++taken;
  }
  items.resize(taken);
  for (Item& it : items) it.inputs.pGeometryDescs = it.c != nullptr ? geometries.data() + it.geometry_first : &it.desc;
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
    for (const auto& live : slots_)
      if (live.state != SlotState::kFree && live.draw_count && block < live.draw_first + live.draw_count &&
          live.draw_first < block + list_instances)
        ring_full = true;
  }
  // The geometry passes this list runs: a section each, a character's sections each (in its BLAS's geometry order).
  const auto geometry_of = [&](const Item& it, uint32_t j) -> const Member* {
    return it.c != nullptr ? &members[it.member_first + j] : nullptr;
  };
  // The counters of the sections whose geometry runs here, then the instances' guard list (build 3 (7)); and the
  // instances' items, which the CPU writes for the GPU (build 3 (5c)), then the characters' mesh records (5d).
  uint32_t geometry_items = 0, skinned_items = 0;  // skinned: the skinning pipeline's, by its skin stream
  bool reads_masks = false;
  for (const Item& it : items) {
    if (it.work == Work::kKeep) continue;
    const uint32_t n = it.c != nullptr ? it.member_count : 1;
    for (uint32_t j = 0; j < n; ++j) {
      const Member* m = geometry_of(it, j);
      ++geometry_items;
      skinned_items += (m != nullptr ? m->d : it.d)->geometry.skin_stride != 0;
      const CutOutSection& cut = m != nullptr ? m->cut : it.cut;
      reads_masks |= cut.judge != 0 || cut.split;
    }
  }
  const uint32_t counter_bytes = draws::kCounterBytes * geometry_items + draws::kGuardBytes;
  const uint32_t items_bytes = static_cast<uint32_t>(items.size() * sizeof(draws::InstanceItem));
  const uint32_t upload_bytes = items_bytes + draws::kCharacterRecordBytes * record_entries;
  Range counters;
  uint32_t upload = 0;
  if (items.empty() || ring_full || !work_alloc_.Allocate(counter_bytes, &counters) ||
      !AllocateBatchUpload(upload_bytes, &upload)) {
    builds_ = before_batch;
    stats_.batches_refused += !items.empty();
    if (counters.bytes != 0) work_alloc_.FreeNow(counters);
    for (Item& it : items) {
      if (it.work == Work::kBuild) {  // its BLAS was not built: built again next time
        if (it.c != nullptr) UndoBuild(*it.c, it.fresh);
        else UndoBuild(*it.s, it.fresh);
      }
      if (it.taken != 0) occurrences(*it.d).taken.Erase(it.taken);  // another list's draw of it may stand in
      for (uint32_t j = 0; it.c != nullptr && j < it.member_count; ++j)
        occurrences(*members[it.member_first + j].d).taken.Erase(members[it.member_first + j].taken);
    }
    slots_[slot].state = SlotState::kFree;
    stats_.draws_no_room += items.size();
    list4->Release();
    return false;
  }
  auto& owner = slots_[slot];
  for (const auto& draw : records) {
    if (draw.stage != DrawRecord::kNoStage)
      owner.PinStage(draw.stage, draw.skinned ? draws::CharacterSlotBytes(draw.stage_rows)
                                              : draws::PropSlotBytes(draw.instance_count));
  }
  for (const auto& item : items)
    if (item.uvs.stamp) owner.PinStage(item.uvs.offset, draws::UvSlotBytes(item.uvs.triangles));
  slots_[slot].batch_offset = upload;
  slots_[slot].batch_bytes = upload_bytes;
  slots_[slot].draw_first = block;
  slots_[slot].draw_count = list_instances;
  accel::ScratchTurns turns{accel::ScratchTurns::Room(scratch_bytes_)};
  for (Item& it : items) {  // each BLAS its share of the batches' scratch, the pool's front
    if (it.work == Work::kKeep) continue;
    it.scratch.offset = turns.Take(it.scratch.bytes, &it.scratch_turn);
    stats_.scratch_turns += it.scratch_turn;
  }
  const uint32_t timing = BeginTiming(list);
  gpu_crash::Mark(list, gpu_crash::Marker::kDrawsSkin);
  // The geometry: counters cleared, then a pass a section, the characters' (from their staged bones) and then the
  // props', with what they share set once (build 3 (5c)). A section's UVs go to the UV soup once its mask is there
  // (its record). Counters in the items' order.
  Use(list, work_, &work->work, ListWork::State::kUav);
  Use(list, soup_, &work->soup, ListWork::State::kUav);
  Use(list, stage_, &work->stage, ListWork::State::kRead);
  const D3D12_GPU_VIRTUAL_ADDRESS work_va = work_->GetGPUVirtualAddress(), stage_va = stage_->GetGPUVirtualAddress();
  slots_[slot].bone_sections.clear();
  slots_[slot].geometry_keys.clear();
  slots_[slot].judged.clear();
  slots_[slot].draw_path = path;
  draws::RecordClearCounters(list, work_va, counters.offset, counter_bytes / 4);
  compute::UavBarrier(list);
  if (geometry_items != 0) {
    Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
    const D3D12_GPU_VIRTUAL_ADDRESS soup_uv_va = soup_uv_->GetGPUVirtualAddress();
    draws::Outputs out;
    out.soup = soup_va;
    out.soup_uv = soup_uv_va;
    out.soup_triangles = soup_triangles_;
    out.counters = work_va;
    if (reads_masks) {
      Use(list, masks_, &work->masks, ListWork::State::kUav);
      out.masks = masks_->GetGPUVirtualAddress();
    }
    draws::BeginGeometryBatch(list, out, stage_va);
    for (const bool skinned : {true, false}) {
      if ((skinned ? skinned_items : geometry_items - skinned_items) == 0) continue;
      draws::SetGeometryKind(list, skinned);
      uint32_t counter = 0;
      for (const Item& it : items) {
        if (it.work == Work::kKeep) continue;
        const uint32_t n = it.c != nullptr ? it.member_count : 1;
        for (uint32_t j = 0; j < n; ++j) {
          const Member* m = geometry_of(it, j);
          const DrawRecord& d = m != nullptr ? *m->d : *it.d;
          const uint32_t index = counter++;
          if ((d.geometry.skin_stride != 0) != skinned) continue;
          const CutOutSection& cut = m != nullptr ? m->cut : it.cut;
          out.soup_uv = cut.mask_record != 0 || cut.judge != 0 ? soup_uv_va : 0;
          out.mask_slot = cut.mask_slot;
          out.judge = cut.judge != 0;
          out.split = cut.split;
          out.strands_at = cut.strands_at;
          out.soup_first = (m != nullptr ? m->s : it.s)->soup.offset;
          out.counters_offset = counters.offset + draws::kCounterBytes * index;
          // A character's bones; a prop needs its slot for its UVs alone, when they were copied for this build.
          const bool prop_uvs = m == nullptr && it.uvs.stamp != 0;
          const draws::Stage staged = prop_uvs ? draws::Stage{stage_va, it.uvs.offset, 0, it.uvs.stamp, true}
                                               : draws::Stage{stage_va, d.stage, d.stage_rows, d.stage_stamp};
          draws::RecordBatchGeometry(list, d.geometry, out, staged, it.work == Work::kBuild);
        }
      }
    }
    for (const Item& it : items) {
      if (it.work == Work::kKeep) continue;
      const uint32_t n = it.c != nullptr ? it.member_count : 1;
      for (uint32_t j = 0; j < n; ++j) {
        const Member* m = geometry_of(it, j);
        const DrawRecord& d = m != nullptr ? *m->d : *it.d;
        slots_[slot].bone_sections.push_back(d.skinned ? d.section : 0);
        slots_[slot].geometry_keys.push_back(m != nullptr ? m->key : it.key);
        slots_[slot].judged.push_back({d.MaskKey(), (m != nullptr ? m->cut : it.cut).judge});
      }
    }
  }
  // The BLASes: built, or refit in place.
  gpu_crash::Mark(list, gpu_crash::Marker::kDrawsBlas);
  Use(list, soup_, &work->soup, ListWork::State::kRead);
  compute::UavBarrier(list);  // the batch before this one on the queue may still be using the scratch
  for (const Item& it : items) {
    if (it.work == Work::kKeep) continue;
    if (it.scratch_turn) compute::UavBarrier(list);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    const Range& blas = it.c != nullptr ? (it.prior ? it.c->prior : it.c->blas) : (it.prior ? it.s->prior : it.s->blas);
    desc.DestAccelerationStructureData = blas_va + blas.offset;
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
  gpu_crash::Mark(list, gpu_crash::Marker::kDrawsInstances);
  // The instances, in this block: a group's consecutive (its records were).
  Use(list, draw_instances_, &work->draw_instances, ListWork::State::kUav);
  draw_ring_next_ = block + list_instances;
  *block_out = block;
  for (const Item& it : items) {
    const uint32_t instances = it.c != nullptr ? 1 : it.d->skinned ? 1 : it.d->instance_count;
    if (groups->empty() || groups->back().serial != it.serial) groups->push_back({it.serial, it.instance_first, 0});
    groups->back().count += instances;
  }
  // The cut-out props whose mesh the batch has solid too: where those draws are (InstanceItem::solid).
  draw_solids_.Clear();
  for (const Item& it : items)
    if (it.c == nullptr && it.d->over != 0) draw_solids_.Insert(it.d->over);
  draw_next_solid_.assign(draw_solids_.size() != 0 ? items.size() : 0, 0);
  for (size_t k = draw_next_solid_.size(); k-- > 0;) {  // from the last on, so each names one after it
    const Item& it = items[k];
    if (it.c != nullptr || it.d->over != 0 || !draw_solids_.Contains(it.d->section)) continue;
    uint32_t& first = draw_solids_[it.d->section];
    draw_next_solid_[k] = first;
    first = static_cast<uint32_t>(k + 1);
  }
  // The items of the one instance pass (build 3 (5c)): each placed from its staging slot; a character's from its first
  // section's (all of them hold its Primitive buffer's placement). A character's mesh records follow the items.
  uint8_t* const upload_bytes_at = batch_upload_bytes_ + upload;
  auto* const table = reinterpret_cast<draws::InstanceItem*>(upload_bytes_at);
  uint32_t record_at = items_bytes;
  bool any_record = false;
  uint64_t triangles = 0, sections_taken = 0;
  for (size_t k = 0; k < items.size(); ++k) {
    const Item& it = items[k];
    const DrawRecord& d = *it.d;
    draws::InstanceItem e;
    e.first = it.instance_first;
    e.count = it.c != nullptr ? 1 : d.skinned ? 1 : d.instance_count;
    const Range& blas_range =
        it.c != nullptr ? (it.prior ? it.c->prior : it.c->blas) : (it.prior ? it.s->prior : it.s->blas);
    // (None where another draw of its section in this batch gave it up: an instance of nothing.)
    const uint64_t blas = blas_range.bytes != 0 ? blas_va + blas_range.offset : 0;
    e.blas_low = static_cast<uint32_t>(blas);
    e.blas_high = static_cast<uint32_t>(blas >> 32);
    // No mesh record (no room for one): alpha.hlsli's kAlphaNoRecord, and the instance's place in the ring.
    uint32_t id = 0x800000u | ((block + it.instance_first) & 0x7FFFFFu);
    uint32_t record_flag = 0;
    if (it.c != nullptr) {
      if (it.c->records.bytes >= 8 * it.geometry_count) {  // its records, a geometry each, from its ID on
        any_record = true;
        id = it.c->records.offset / 8;
        e.record_table = record_at;
        e.record_count = it.geometry_count;
        for (uint32_t j = 0; j < it.member_count; ++j) {
          const Member& m = members[it.member_first + j];
          const uint32_t entry[3] = {m.s->soup.offset | m.cut.flags, m.cut.mask_record, SectionAlbedoRecord(*m.s)};
          for (uint32_t part = 0; part < m.cut.Geometries(); ++part) {
            memcpy(upload_bytes_at + record_at, entry, sizeof(entry));
            record_at += draws::kCharacterRecordBytes;
          }
          stats_.draws_masked += m.cut.mask_record != 0;
          stats_.draws_split += m.cut.split;
          stats_.draws_whole += m.cut.mask_record == 0 && (m.cut.flags & kClothesSection) != 0;
          stats_.draws_with_strands += m.cut.strands_at != draws::kNoStrands;
        }
      }
    } else if (it.s->record.bytes != 0) {  // its ID names its mesh record, which its first instance writes
      any_record = true;
      id = it.s->record.offset / 8;
      record_flag = draws::kItemRecord;
      e.soup_first = it.s->soup.offset | it.cut.flags;
      e.mask_record = it.cut.mask_record;
      e.albedo_record = SectionAlbedoRecord(*it.s);
      e.triangles = it.s->triangles;
      stats_.draws_masked += it.cut.mask_record != 0;
      stats_.draws_with_strands += it.cut.strands_at != draws::kNoStrands;
    }
    // Characters and props are not static: the probes' rays (kStatic) pass them by.
    uint32_t mask = draws::kAllInstances & ~draws::kStatic;
    if (!CastsNow(d.casts, d.skinned)) mask &= ~(draws::kCasters | draws::kBodies);
    if (!it.body) mask &= ~draws::kBodies;
    if (it.body || !it.one_sided) mask &= ~draws::kOneSided;
    e.id_mask = (id & 0xFFFFFFu) | (mask << 24);
    e.stage_offset = d.stage;
    e.stage_stamp = d.stage_stamp;
    e.flags =
        (d.skinned ? draws::kItemCharacter : 0) | record_flag | (it.one_sided && !it.body ? draws::kItemOneSided : 0);
    stats_.draws_one_sided += it.one_sided && !it.body;
    if (it.c == nullptr && !draw_next_solid_.empty()) {
      const bool layer = d.over != 0;
      e.solid = layer ? draw_solids_[d.over] : draw_next_solid_[k];
      if (layer && e.solid != 0) e.flags |= draws::kItemLayer, ++stats_.draws_layers;
    }
    table[k] = e;
    // What each of its instances in the draw ring is (build 3 (7): a guard's note or a failed check names it).
    const RingInfo info = {it.key,
                           it.serial,
                           frame_,
                           it.triangles,
                           static_cast<uint8_t>(it.c != nullptr ? 2
                                                : d.skinned     ? 1
                                                                : 0),
                           static_cast<uint8_t>(it.work == Work::kKeep    ? 0
                                                : it.work == Work::kRefit ? 1
                                                                          : 2),
                           static_cast<uint8_t>(path)};
    for (uint32_t i = 0; i < e.count && block + it.instance_first + i < kDrawRing; ++i)
      ring_info_[block + it.instance_first + i] = info;
    triangles += it.triangles;
    const uint32_t sections = it.c != nullptr ? it.member_count : 1;
    sections_taken += sections;
    stats_.sections_built += it.work == Work::kBuild ? sections : 0;
    stats_.sections_refit += it.work == Work::kRefit ? sections : 0;
    stats_.sections_kept += it.work == Work::kKeep ? sections : 0;
    if (it.c != nullptr) {
      stats_.characters_built += it.work == Work::kBuild;
      stats_.characters_refit += it.work == Work::kRefit;
    }
  }
  if (any_record) {
    Use(list, records_, &work->records_state, ListWork::State::kUav);
    Use(list, albedo_records_, &work->albedo_records, ListWork::State::kUav);
  }
  draws::RecordInstances(list, batch_upload_->GetGPUVirtualAddress() + upload, static_cast<uint32_t>(items.size()),
                         draw_instances_->GetGPUVirtualAddress(), block, list_instances, stage_va,
                         any_record ? records_->GetGPUVirtualAddress() : 0,
                         any_record ? albedo_records_->GetGPUVirtualAddress() : 0, work_va,
                         counters.offset + draws::kCounterBytes * geometry_items);
  EndTiming(list, work, timing, kDraws);
  // Exactly the counters and the guard list: the allocation is rounded up to 256 bytes, and what lies past is stale.
  AddBulk(slot, Bulk::What::kDrawCounters, 0, 0, {counters.offset, counter_bytes});
  work_alloc_.Free(counters, frame_);
  slots_[slot].check_groups = static_cast<uint32_t>(items.size());
  for (const Item& it : items) {  // undone if the list never runs
    if (it.work != Work::kBuild) continue;
    (it.c != nullptr ? slots_[slot].characters : slots_[slot].sections).push_back(it.key);
  }
  work->records.push_back(slot);
  stats_.draws += sections_taken;
  stats_.draw_geometry += geometry_items;
  stats_.draw_triangles += triangles;
  return true;
}

// The masks longest undrawn given back, once more are held than kKeptDrawMasks.
void Manager::Impl::DropMasks() {
  uint32_t used = 0;
  for (const auto& [key, m] : draw_masks_) used += m.slots;
  const auto capacity = std::min(mask_slots_, 4096u);
  const bool pressure = used + std::max(draws::kHairMaskSlots, draws::kStrandsSlots) > capacity;
  if (!pressure && draw_masks_.size() <= kKeptDrawMasks) return;
  std::vector<std::pair<uint64_t, uint64_t>> old;  // the draw frame last drawn in, the section
  for (const auto& [section, m] : draw_masks_)
    if (draw_frames_ - m.last > kMaskUnseenFrames) old.push_back({m.last, section});
  std::sort(old.begin(), old.end());
  if (!pressure) old.resize(std::min(old.size(), draw_masks_.size() - kKeptDrawMasks));
  for (const auto& [last, section] : old) {
    const auto m = draw_masks_.find(section);
    mask_alloc_.Free({m->second.slot * 256, 256 * m->second.slots}, frame_);
    draw_masks_.erase(m);
    ++stats_.draw_masks_dropped;
  }
}

// Sections not drawn in the last kSectionUnseenFrames frames whose draws were processed (draw_frames_), or, for one the
// game does not cast with that was last taken for a check alone (not wanted every frame: Section::caster), in the last
// kNonCasterUnseenChecks checks: their triangles, BLAS and record freed (after the quarantine).
void Manager::Impl::DropSections() {
  DropMasks();
  for (auto it = staged_uvs_.begin(); it != staged_uvs_.end();)
    it = frame_ - it->second.frame > kDrawBlockPresents ? staged_uvs_.erase(it) : std::next(it);
  for (auto it = bodies_.begin(); it != bodies_.end();)
    it = draw_frames_ - it->second > kBodyUnseenFrames ? bodies_.erase(it) : std::next(it);
  for (auto it = one_sided_.begin(); it != one_sided_.end();)
    it = draw_frames_ - it->second > kBodyUnseenFrames ? one_sided_.erase(it) : std::next(it);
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
    if (s.albedo != kNoWord) section_alloc_.Free({s.albedo * 256, 256}, frame_);
    ++stats_.sections_dropped;
    it = sections_.erase(it);
  }
  for (auto it = characters_.begin(); it != characters_.end();) {  // build 3 (5d)
    Character& c = it->second;
    if (draw_frames_ - c.last <= kSectionUnseenFrames) {
      ++it;
      continue;
    }
    if (c.blas.bytes != 0) blas_alloc_.Free(c.blas, frame_);
    if (c.prior.bytes != 0) blas_alloc_.Free(c.prior, frame_);
    if (c.records.bytes != 0) records_alloc_.Free(c.records, frame_);
    ++stats_.characters_dropped;
    it = characters_.erase(it);
  }
}

}  // namespace ff7rt::capture
