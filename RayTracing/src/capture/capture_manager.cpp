// Record slots, readback processing, present and the public capture API.
// SPDX-License-Identifier: MIT

#include "capture/capture_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "capture/native_leaf.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"
#include "lamps/lamp_pattern.h"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Record slots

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
      // Only a completed scene list can make new levels visible.
      if (s.leaf_levels) leaf::cache.available.fetch_or(s.leaf_levels);
      if (s.table_region != kNoWord) free_table_regions_.push_back(s.table_region);
      // Only a completed build can make a region eligible for in-place updates.
      // A discarded recording never reaches this path. Keep the newest submission.
      if (s.foliage_region < kSceneRegions) foliage_[s.foliage_region].built |= s.foliage_built;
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
          if (item < s.judged.size() && s.judged[item].copied != 0 && c[8] != 0) {
            const auto mask = draw_masks_.find(s.judged[item].key);
            const auto section = sections_.find(s.geometry_keys[item]);
            if (mask != draw_masks_.end() && mask->second.copied == s.judged[item].copied &&
                section != sections_.end() && section->second.triangles == c[8]) {
              mask->second.judged = s.judged[item].copied;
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
  base_surveys_ = found_now || decodes || history_.Watching(frame_);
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
  // The native submission may be between callbacks. Do not build dependent lists or signal this batch yet.
  if (preparing_) return;
  // The check sampled lately (RecordSample), once the list it was sampled in is submitted: traced against the scene of
  // its view that a sun's draw built, once that draw's list is submitted to the same queue; when none comes (the scene
  // is off, its View could not be read, a list of a later frame is submitted, so its frame's sun's draw is past, or
  // kCheckOwnScenePresents went by), against a scene of its own. Report a delay without recycling its storage after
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
    } else if (frame_ - pc.sampled_frame == kCheckWaitFrames) {
      ++stats_.checks_no_scene;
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
  builds_.Advance();
  uv_bytes_this_frame_ = 0;
  for (auto& [submitted_to, q] : queues_) {
    if (q.submitted.empty() && !q.own_pending) continue;
    // Leave every slot reserved on failure. Retry the entire batch at the next present.
    if (!EnsureFence(submitted_to, q) || Fail(Fault::Signal, submitted_to) ||
        FAILED(submitted_to->Signal(q.fence, q.value + 1)))
      continue;
    q.own_pending = false;
    ++q.value;
    for (const uint32_t slot : q.submitted) {
      slots_[slot].state = SlotState::kInFlight;
      slots_[slot].fence_value = q.value;
    }
    q.submitted.clear();
  }
  // If a fence advances halfway through the scan, a later slot could otherwise report "already done"
  // a present before the slot with the actual decode counters, even when both have the same fence value.
  for (auto& [queue, q] : queues_)
    if (q.fence != nullptr) {
      const auto value = Completed(queue, q);
      if (value != UINT64_MAX) q.completed = value;
    }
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
    slots_[i].views.reset();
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
  if (impl_->Initialize(device, settings, error)) return true;
  Shutdown();
  return false;
}
void Manager::Shutdown() {
  impl_->Shutdown();
}
Manager::Upload Manager::ReserveUpload(ListWork* work, uint32_t banks) {
  std::lock_guard lock(impl_->mutex_);
  if (!impl_->readback_bytes_ || impl_->Stale(*work) || banks > impl_->published_uploads_.size()) return {};
  uint64_t used = 0;
  for (const auto& owner : impl_->slots_)
    if (owner.state != SlotState::kFree && owner.upload_bank < banks) used |= 1ull << owner.upload_bank;
  for (uint32_t bank = 0; bank < banks; ++bank) {
    if (used & (1ull << bank)) continue;
    const auto index = impl_->AllocateSlot(Purpose::kScene);
    if (index == Impl::kSlots) break;
    impl_->slots_[index].upload_bank = bank;
    impl_->Track(work, index);
    impl_->published_uploads_[bank] = 0;
    return {bank, impl_->slots_[index].use};
  }
  return {};
}

bool Manager::RetainUpload(ListWork* work, Upload upload) {
  std::lock_guard lock(impl_->mutex_);
  if (impl_->Stale(*work) || !upload.generation || upload.bank >= impl_->published_uploads_.size() ||
      impl_->published_uploads_[upload.bank] != upload.generation)
    return false;
  for (auto index : work->records)
    if (impl_->slots_[index].upload_bank == upload.bank) return true;
  const auto index = impl_->AllocateSlot(Purpose::kScene);
  if (index == Impl::kSlots) return false;
  impl_->slots_[index].upload_bank = upload.bank;
  impl_->Track(work, index);
  return true;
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
void Manager::AtExecute(ID3D12CommandQueue* queue, ListWork* work, Submission* pending) {
  Submission immediate;
  impl_->AtExecute(queue, work, pending ? pending : &immediate);
  if (!pending) FinishExecute(queue, &immediate);
}
void Manager::FinishExecute(ID3D12CommandQueue* queue, Submission* pending) {
  if (pending) impl_->FinishExecute(queue, pending);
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
uint32_t Manager::DrawMaskSlot(uint64_t mask_key) const {
  return impl_->DrawMaskSlot(mask_key);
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
