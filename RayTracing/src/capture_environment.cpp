// The environment's capture (capture_manager.hpp, docs/plan.md "Stage 1 in game: the capture"): per rendering group
// its copies, generations, cuts, decodes and BLASes, the masks of its cut-out materials and its mesh records; the
// surveys that start them and the readbacks that move them on.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "accel.hpp"
#include "capture.hpp"
#include "capture_internal.hpp"
#include "capture_manager.hpp"
#include "compute.hpp"
#include "gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Groups and generations

bool Manager::Impl::PlanCopy(Group& g, PassKind kind, uint32_t mask) {
  const int k = Index(kind);
  CopyRequest r;
  Range ranges[5] = {};
  for (uint32_t a = 0; a <= survey::ArrayCount(kind); ++a) {
    if ((mask >> a & 1) == 0) continue;
    const uint64_t bytes = uint64_t{g.counts[k][a]} * survey::DwordsPerElement(kind, a) * 4;
    if (bytes > copies_bytes_ || !copies_alloc_.Allocate(static_cast<uint32_t>(bytes), &ranges[a])) {
      for (uint32_t b = 0; b < a; ++b) copies_alloc_.FreeNow(ranges[b]);
      NoRoom("copies", bytes, copies_bytes_);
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
  if (k == kC && (mask & kMipsMask)) g.mips_verified = false;
  g.copy[k] = r;
  return true;
}

void Manager::Impl::CancelCopy(CopyRequest& r) {
  copy_words_.Give(r.status_word, frame_);
  r = CopyRequest{};
}

void Manager::Impl::StartGeneration(Group& g) {
  g.next = Generation{};
  Enter(g.next, Stage::kCopying);
  g.next.serial = next_serial_++;
  g.next.started = frame_;
  g.rebuild_frame = frame_;
}

void Manager::Impl::FreeGeneration(Generation& n) {
  for (Range* r :
       {&n.runs, &n.entries, &n.mesh_triangles, &n.entry_offsets, &n.mesh_base, &n.uv_stage, &n.wind_indices})
    work_alloc_.Free(*r, frame_);
  records_alloc_.Free(n.records, frame_);
  for (const Range& r : n.soup) soup_alloc_.Free(r, frame_);
  for (const Range& r : n.blas) blas_alloc_.Free(r, frame_);
  work_words_.Give(n.size.status_word, frame_);
  work_words_.Give(n.decode.status_word, frame_);
  n = Generation{};
}

// Retire the entire failed ticket: `meshes` of the cut lost the mip it takes. Only a previously completed generation
// can serve while the table changes. A missing survey and a failed vertex
// check still force a fresh copy with no shortcut.
void Manager::Impl::ResidencyLost(Group& g, uint32_t meshes, bool missing_survey) {
  const Generation& n = g.next;
  ++stats_.generations_lost;
  stats_.meshes_lost += meshes;
  if (n.stage == Stage::kDecode && gpu_crash::DredOn()) {  // (tools/check_place.py reads this line)
    char line[256];
    snprintf(line, sizeof(line),
             "Refresh before decode %s at present %llu, entries %u, cut age %llu, cull age %llu, mips %s to %s.",
             Hex(g.fingerprint).c_str(), static_cast<unsigned long long>(frame_), n.cut_counters[0],
             static_cast<unsigned long long>(frame_ - n.cut_frame),
             static_cast<unsigned long long>(frame_ - g.found_frame[kC]), Hex(g.copied_mips_hash).c_str(),
             Hex(g.mips_hash).c_str());
    gpu_crash::Trail(line);
    if (decode_notes_.size() < 256) decode_notes_.emplace_back(line);
    else ++decode_notes_dropped_;
  }
  FreeGeneration(g.next);
  g.redo_copy = true;
  if (g.active.stage == Stage::kComplete && !missing_survey) {
    g.rejected = true;
    if (g.mips_verified) g.cuts.Rejected(g.copied_mips_hash, frame_);
  }
}

void Manager::Impl::Swap(Group& g) {
  Generation& a = g.active;
  Generation& n = g.next;
  const bool rebuild = a.stage == Stage::kComplete;
  uint32_t built = 0, reused = 0;
  uint64_t bytes = 0;
  for (size_t p = 0; p < n.prefabs.size(); ++p) {
    if (n.prefabs[p] == PrefabState::kReuse && p < a.blas.size()) {
      n.blas[p] = a.blas[p];  // it now belongs to this generation
      a.blas[p] = Range{};
      n.compact[p] = a.compact[p];
      n.to_compact += n.compact[p] != 0;
      ++reused;
    } else if (n.prefabs[p] == PrefabState::kBuilt) {
      ++built;
    }
    bytes += n.blas[p].bytes;
  }
  g.take_coarser = false;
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
  g.cuts.Reset(g.copied_mips_hash, g.mips_verified);
  g.rejected = false;
  g.first_size = 0;
  n = Generation{};
}

void Manager::Impl::FreeCaptures(Group& g) {
  for (const CaptureKind kind : {CaptureKind::kMasks, CaptureKind::kAlbedo}) {
    const bool masks = kind == CaptureKind::kMasks;
    Group::Capture& c = masks ? g.masks : g.albedo;
    Allocator& pool = masks ? mask_alloc_ : albedo_alloc_;
    work_alloc_.Free(c.table, frame_);
    for (const uint32_t slot : c.slots) pool.Free({slot * 256, 256}, frame_);
    for (const uint32_t slot : c.replaced) pool.Free({slot * 256, 256}, frame_);
    Group::Capture::Round& r = c.round;
    if (r.active) {  // its readback will find no group: everything goes back now, after the quarantine
      pool.Free({r.first_slot * 256, r.capacity * 256}, frame_);
      work_alloc_.Free(r.list, frame_);
      work_words_.Give(r.status_word, frame_);
    }
    c = Group::Capture{};
  }
}

void Manager::Impl::Drop(Group& g) {
  FreeCaptures(g);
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

void Manager::Impl::Advance(Group& g) {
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
        NoRoom("work", uint64_t{4} * std::max(meshes, entries), work_bytes_);
        return;
      }
      if (!work_alloc_.Allocate(4 * entries, &offsets)) {
        work_alloc_.FreeNow(triangles);
        NoRoom("work", uint64_t{4} * entries, work_bytes_);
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
      if (g.copies[kM][1].bytes != 0) {  // the meshlets' bounds the decode checks each vertex against (build 3 (7c))
        r.cull_data = g.copies[kM][1].offset;
        r.cull_count = g.counts[kM][1];
      }
    }
  }
  // A cut can refer to pool slots the game has already streamed out, even while a freshly sized request waits for
  // soup space: the culling passes watch for that (UpdateWants, ProcessSurvey). On a long absence require a recent
  // survey when the base pass returns. Shadow-only groups may have no main-view survey.
  if (n.stage == Stage::kDecode && n.cut_frame != 0 && settings_.survey_every != 0 && Found(g, kB) && !Found(g, kC) &&
      frame_ - n.cut_frame >= kShadowAfterFrames) {
    ResidencyLost(g, 0, true);
    return;
  }
  if (n.stage == Stage::kDecode && n.decode.mode == 0) {
    uint64_t total = 0;
    for (const uint32_t t : n.triangles) total += t;
    if (total == 0) {
      Enter(n, Stage::kBuild);  // nothing to decode or build
    } else {
      const uint32_t meshes = static_cast<uint32_t>(n.triangles.size());
      std::vector<Range> soup;
      survey::SoupMap map;
      Range base, stage;
      uint32_t word = kNoWord;
      const auto give_back = [&] {
        for (const Range& r : soup) soup_alloc_.FreeNow(r);
      };
      // Some is left for the characters and props, which stand nearest; by a rebuild to a finer cut, whose group
      // shows its older one meanwhile, more: for groups new to the scene and for those that end in fewer triangles.
      uint64_t held = 0;
      for (const uint32_t t : g.active.triangles) held += t;
      const bool finer = g.active.stage == Stage::kComplete && total > held;
      const uint32_t leave = soup_triangles_ / (finer ? 8 : 16);
      if (!TakeSoup(n.triangles, total, leave, &soup, &map)) {
        NoRoom("soup", total * 36, uint64_t{soup_triangles_ - leave} * 36);
        return;
      }
      // Keep the UV tile private to this request until its readback, including delayed submissions.
      const auto tile = std::min(static_cast<uint32_t>(total), survey::kUvTile);
      if (!work_alloc_.Allocate(4 * meshes, &base) ||
          ((gpu_crash::DredOn() || settings_.inspect_views || settings_.wind_map) &&
           !work_alloc_.Allocate(12 * tile, &stage))) {
        if (base.bytes != 0) work_alloc_.FreeNow(base);
        give_back();
        NoRoom("work", uint64_t{4} * meshes + uint64_t{12} * tile, work_bytes_);
        return;
      }
      if (!work_words_.Take(&word)) {
        give_back();
        work_alloc_.FreeNow(base);
        if (stage.bytes != 0) work_alloc_.FreeNow(stage);
        ++stats_.no_status;
        return;
      }
      stats_.soup_shared_out += soup.size() > 1;
      n.soup = std::move(soup);
      n.mesh_base = base;
      n.uv_stage = stage;
      n.decode = n.size;
      n.decode.mode = 2;
      n.decode.status_word = word;
      n.decode.ticket = Ticket();
      n.decode.mesh_base = base.offset;
      n.decode.uv_stage = stage.offset;
      if (settings_.wind_map && g.fingerprint == 0xa5196a80fd778f3eull && meshes == 12 && n.triangles[2] == 50344 &&
          n.triangles[3] == 9591) {
        if (work_alloc_.Allocate(59935 * 12, &n.wind_indices)) n.decode.wind_map = n.wind_indices.offset;
        else Note("Wind map skipped: no workspace for the decoded indices.");
      }
      n.decode.soup = map;
      n.decode.soup_triangles = static_cast<uint32_t>(total);
    }
  }
  if (n.stage == Stage::kBuild && !n.planned && g.prefabs_known) PlanPrefabs(g);
}

bool Manager::Impl::TakeSoup(const std::vector<uint32_t>& triangles, uint64_t total, uint64_t leave,
                             std::vector<Range>* taken, survey::SoupMap* map) {
  if (total + leave > soup_alloc_.free_bytes()) return false;
  uint32_t first = 0;  // of the group's triangles, the first without room yet
  for (size_t m = 0; first < total;) {
    Range piece;
    uint32_t n = static_cast<uint32_t>(total);
    // Rounded down, as an allocation's length is rounded up.
    const uint32_t longest = soup_alloc_.longest_free() & ~255u;
    if (first != 0 || n > longest)
      for (n = 0; m < triangles.size() && triangles[m] <= longest - n; ++m) n += triangles[m];
    if (n == 0 || taken->size() == survey::kSoupPieces || !soup_alloc_.Allocate(n, &piece)) {
      for (const Range& r : *taken) soup_alloc_.FreeNow(r);
      taken->clear();
      return false;
    }
    map->pieces[taken->size()] = {first, piece.offset};
    taken->push_back(piece);
    first += n;
  }
  return true;
}

// Per prefab: no triangles (no BLAS), the generation in use's BLAS (a rebuild where none of its meshes changed), or a
// build.
void Manager::Impl::PlanPrefabs(Group& g) {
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
  n.compact.assign(count, 0);
  n.to_compact = 0;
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
// rebuild_frames per group and max_rebuilding at a time: first the groups the game draws now, of them the longest
// waiting. A rebuild counts among those while a pass that can take its next step finds its group. Out of view it is
// parked until the view comes back, and holds none of the others up: until 2026-12-24 it held its place for
// stuck_frames, and while the camera moved through a town eight such kept forty groups in view waiting, whose walls
// stood in our scene as they no longer were (docs/recon.md, "Our copy before the drawn surface"). At most
// kMostParked are kept, the last parked, and where memory runs short none for longer than a glance away. A cut left as
// only coarser (ProcessCut) is taken by a rebuild of its own once it has stood coarsen_frames or memory runs short: one
// such at a time, after the groups whose mips changed, and only of a group the base pass draws (found by its last
// survey, a few frames' readback allowed; another's would wait for a pass that does not come, and be swapped in when
// the group is looked at again: the coarse cut just when the finer one is wanted).
void Manager::Impl::PlanRebuilds() {
  uint32_t rebuilding = 0, coarsening = 0;
  int memory_short = -1;  // not asked yet
  const auto short_of_memory = [&] {
    if (memory_short < 0) memory_short = MemoryShort() ? 1 : 0;
    return memory_short == 1;
  };
  const uint64_t drawn_within = uint64_t{settings_.survey_every} + kSurveyReadFrames;
  const auto drawn = [&](const Group& g) {
    return DecodeBatches::Recent(frame_, g.drawn_frame, settings_.survey_every, kSurveyReadFrames);
  };
  const auto held = [&](const Group& g) { return Found(g, kB) || Found(g, kS); };
  const auto moves = [&](const Group& g) {
    const Generation& n = g.next;
    if (n.stage == Stage::kCut || n.stage == Stage::kBuild) return true;  // they need no pass
    return frame_ - n.since < settings_.stuck_frames && (n.stage == Stage::kCopying ? Found(g, kC) : held(g));
  };
  std::vector<Group*> parked;
  const auto coarsen_due = [&](const Group& g) {
    if (g.coarser_frame == 0 || g.found_frame[kB] == 0 || frame_ - g.found_frame[kB] > drawn_within) return false;
    return frame_ - g.coarser_frame >= settings_.coarsen_frames || short_of_memory();
  };
  std::vector<Group*> waiting;
  for (auto& [fp, g] : groups_) {
    if (g.active.stage == Stage::kNone && g.next.stage == Stage::kNone) {
      if (g.redo_copy) {  // build 3 (7c): a first generation dropped as stale: its mips copied again first
        if (frame_ - g.rebuild_frame < kStaleRetryFrames || !PlanCopy(g, PassKind::kCulling, kMipsMask)) continue;
        g.copied_mips_hash = g.mips_hash;
        g.mips_changed_frame = 0;
        g.redo_copy = false;
      }
      StartGeneration(g);
      continue;
    }
    if (g.active.stage != Stage::kComplete) continue;
    if (g.next.stage != Stage::kNone) {
      if (moves(g)) {
        ++rebuilding;
        coarsening += g.take_coarser;
      } else {
        parked.push_back(&g);
      }
      continue;
    }
    if (!g.copy[kC].done || frame_ - g.rebuild_frame < settings_.rebuild_frames) continue;
    // Streaming at a boundary can alternate the same two or three tables
    // for minutes. Remember only decisions relative to the active cut.
    // A restored UV source takes priority even when the geometry matches.
    const bool upgrade =
        g.active.uv_less && DecodeBatches::Recent(frame_, g.uv_seen, settings_.survey_every, kSurveyReadFrames);
    if ((!g.redo_copy || g.rejected) && !upgrade) {
      const auto match = g.cuts.Revisit(g.mips_hash, settings_.coarsen_frames != 0, g.rejected);
      if (match != CutHistory::Match::kUnknown) {
        g.redo_copy = false;
        g.rejected = false;
        g.mips_changed_frame = 0;
        if (match == CutHistory::Match::kSame) {
          g.coarser_frame = 0;
          ++stats_.same_revisited;
        } else {
          if (!g.coarser_frame) g.coarser_frame = frame_;
          ++stats_.coarser_revisited;
        }
      }
    }
    if (!upgrade && (g.rejected || !g.redo_copy) && g.cuts.Settling(g.mips_hash, frame_, g.table_changed)) continue;
    if (g.mips_hash != g.cuts.considered || g.redo_copy || coarsen_due(g)) waiting.push_back(&g);
  }
  size_t most_parked = kMostParked * size_t{settings_.max_rebuilding}, unseen = 0;
  std::sort(parked.begin(), parked.end(), [](const Group* x, const Group* y) { return x->next.since > y->next.since; });
  for (Group* g : parked) {
    const bool away = frame_ - g->drawn_frame > kGlanceFrames;
    if (unseen < most_parked && !(away && short_of_memory())) {
      ++unseen;
      continue;
    }
    FreeGeneration(g->next);
    ++stats_.rebuilds_parted;
  }
  const auto order = [&](const Group* g) {  // (a cut left that is due, its mips as copied: after those that changed)
    return std::pair(!drawn(*g), g->redo_copy || g->mips_changed_frame != 0 ? g->mips_changed_frame
                                                                            : (uint64_t{1} << 62) + g->coarser_frame);
  };
  std::sort(waiting.begin(), waiting.end(), [&](const Group* x, const Group* y) { return order(x) < order(y); });
  for (Group* g : waiting) {
    if (rebuilding >= settings_.max_rebuilding) break;
    const bool take = coarsen_due(*g);
    // One whose batch no pass brings waits, so only some do. One the game holds and does not draw is built like any
    // other (that its new mips are only coarser, which frees memory, its cut has to say first).
    if (!held(*g) && (unseen++ >= most_parked || short_of_memory())) continue;
    if (g->mips_hash == g->cuts.considered && !g->redo_copy && (!take || coarsening != 0)) continue;
    if (!PlanCopy(*g, PassKind::kCulling, kMipsMask)) break;  // no room: later
    g->copied_mips_hash = g->mips_hash;
    g->mips_changed_frame = 0;
    g->redo_copy = false;
    g->rejected = false;
    g->take_coarser = take;
    coarsening += take;
    StartGeneration(*g);
    ++rebuilding;
    ++stats_.rebuilds;
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Recording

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

// ---------------------------------------------------------------------------------------------------------------
// Readbacks

void Manager::Impl::ProcessSurvey(Slot& s, const survey::SurveyRecord& record) {
  const int k = Index(s.kind);
  // The masked prepass and the albedo: which groups it reads (it makes none: the chains do); rounds: their lists.
  if (s.kind == PassKind::kMasked || s.kind == PassKind::kAlbedo) {
    for (uint32_t e = 0; e < survey::kElements; ++e) {
      const survey::ElementInfo& info = record.elements[e];
      if (!info.referenced) continue;
      const auto it = groups_.find(info.fingerprint);
      if (it != groups_.end()) (s.kind == PassKind::kMasked ? it->second.masks : it->second.albedo).seen_frame = frame_;
    }
    return;
  }
  // Build 61: a frame whose base pass was surveyed (NoteFit asks whether a group was drawn in the frame it judged).
  if (s.kind == PassKind::kBase && surveyed_[(surveyed_next_ + kSurveyedFrames - 1) % kSurveyedFrames] != s.frame)
    surveyed_[surveyed_next_++ % kSurveyedFrames] = s.frame;
  for (uint32_t e = 0; e < survey::kElements; ++e) {
    const survey::ElementInfo& info = record.elements[e];
    if (!info.held || info.fingerprint == 0) continue;
    // A shadow mesh pass decodes groups the main view's chain made (its own views' chains are not ours: a group only
    // they know could never be copied; session 32).
    if (s.kind == PassKind::kShadowMesh && groups_.count(info.fingerprint) == 0) continue;
    auto [it, inserted] = groups_.try_emplace(info.fingerprint);
    Group& g = it->second;
    if (inserted) {
      g.fingerprint = info.fingerprint;
      g.first_frame = frame_;
      ++stats_.groups_new;
    }
    if (settings_.wind_views && s.kind == PassKind::kBase && info.referenced && s.views && s.views->wind) {
      const auto& wind = *s.views->wind;
      const uint32_t stable = wind.Stable(e);
      if (settings_.wind_map && !wind_cached_ && info.fingerprint == 0xa5196a80fd778f3eull && record.wind[3] == 2 &&
          stable == 7) {
        wind_cached_ = true;
        // These one-time results arrive during streaming when the group note limit is often reached.
        decode_notes_.push_back("Wind clip retained at present " + std::to_string(s.frame) + ".");
      }
      if (settings_.wind_cache && info.fingerprint == 0xa5196a80fd778f3eull && decode_notes_.size() < 1024 &&
          (!wind_cached_ || record.wind[3] != 0)) {
        const auto& t = g.active.triangles;
        decode_notes_.push_back("Wind cache at present " + std::to_string(s.frame) + " state " +
                                std::to_string(record.wind[3]) + " sums " + Hex(record.wind[0]) + " " +
                                Hex(record.wind[1]) + " " + Hex(record.wind[2]) + " triangles " +
                                (t.size() == 12 ? std::to_string(t[2]) + " " + std::to_string(t[3]) : "pending"));
      }
      if (settings_.wind_probe && info.fingerprint == 0xa5196a80fd778f3eull && decode_notes_.size() < 1024) {
        decode_notes_.push_back("Wind probe at present " + std::to_string(s.frame) + " indexed " +
                                std::to_string(record.wind[0]) + " sampled " + std::to_string(record.wind[1]) +
                                " invalid " + std::to_string(record.wind[2]) + " max milli-cm " +
                                std::to_string(record.wind[3]));
      }
      if (!g.wind_report || s.frame >= g.wind_report + 120 || stable != g.wind_stable) {
        g.wind_report = s.frame;
        g.wind_stable = stable;
        if (decode_notes_.size() < 1024)
          decode_notes_.push_back("Wind views " + Hex(g.fingerprint) + " at present " + std::to_string(s.frame) +
                                  " element " + std::to_string(e) + " " + wind.Describe(e));
        else ++decode_notes_dropped_;
      }
    }
    g.last_frame = frame_;
    g.replaced_frame = 0;
    const uint32_t arrays = survey::ArrayCount(s.kind);
    bool changed = false;
    for (uint32_t a = 0; a <= arrays; ++a) changed |= g.found_frame[k] != 0 && g.counts[k][a] != info.count[a];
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
      g.first_size = g.uv_seen = 0;
      g.rejected = false;
      if (s.kind == PassKind::kCulling) {
        g.prefabs_requested = g.prefabs_known = false;
        g.lod_prefabs = true;
        g.prefabs.clear();
        g.spheres.clear();
      }
      ++stats_.arrays_changed;
    }
    for (uint32_t a = 0; a <= arrays; ++a) g.counts[k][a] = info.count[a];
    g.found_frame[k] = frame_;
    const bool drawn = info.referenced;  // (else the batch only holds it: out of view, or hidden)
    if (drawn && (s.kind == PassKind::kBase || s.kind == PassKind::kShadowMesh)) g.drawn_frame = frame_;
    // The global slot: the group seen there before it has been replaced.
    uint32_t global = 0xFFFFFFFFu;
    // The origin from the main view's passes alone (the base pass's rendering groups, the culling pass's culling
    // groups: the same in captures 7739 and 8775); a shadow view's may differ (session 32: two groups at 0 0 0).
    if (s.kind == PassKind::kBase || s.kind == PassKind::kCulling) {
      memcpy(g.origin, info.origin, sizeof(g.origin));
      g.has_origin = true;
    }
    if (s.kind == PassKind::kBase && drawn &&
        g.drawn_at[(g.drawn_next + Group::kDrawnFrames - 1) % Group::kDrawnFrames] != s.frame)
      g.drawn_at[g.drawn_next++ % Group::kDrawnFrames] =
          s.frame;  // build 61: drawn in the frame the survey was recorded
    if (s.kind == PassKind::kBase && drawn && g.absent &&
        s.frame >= g.absent_from) {  // build 61: the game draws it again
      g.absent = false;
      ++stats_.groups_back;
      Note("Group " + Hex(g.fingerprint) + " back in our scene: the game draws it again.");
    }
    if (s.kind == PassKind::kBase || s.kind == PassKind::kShadowMesh) {
      // (A shadow mesh pass's entries name the element itself: its global number is not known there.)
      if (s.kind == PassKind::kBase) global = record.group_base + e;
      if (s.texcoords) g.uv_seen = frame_;
      // A group built UV-less is built again once a pass with the texture coordinates finds it in use.
      if (s.texcoords && g.active.stage == Stage::kComplete && g.active.uv_less && g.next.stage == Stage::kNone &&
          !g.redo_copy) {
        g.redo_copy = true;
        ++stats_.uv_rebuilds;
      }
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
      if (record.least_size > 0 && (g.least_size == 0 || record.least_size < g.least_size))
        g.least_size = record.least_size;
      if (g.mips_hash != info.mips_hash) g.table_changed = frame_;
      g.mips_hash = info.mips_hash;  // a difference from the copy's is rebuilt (PlanRebuilds)
      // The generation being built: mips it takes gone since its copy, or none of them. (A watch is of the generation
      // there when the survey was recorded.)
      Generation& n = g.next;
      if (info.watched && s.frame >= n.started &&
          (n.stage == Stage::kCut || n.stage == Stage::kSize || n.stage == Stage::kDecode)) {
        if (info.lost != 0) {
          ResidencyLost(g, info.lost);
        } else if (info.mips_hash != g.copied_mips_hash && !n.moved) {
          n.moved = true;
          ++stats_.tables_moved;
        }
      }
      const bool idle = g.active.stage == Stage::kComplete && g.next.stage == Stage::kNone;
      if (g.mips_hash == (idle ? g.cuts.considered : g.copied_mips_hash)) g.mips_changed_frame = 0;
      else if (g.mips_changed_frame == 0) g.mips_changed_frame = frame_;
    }
    if (CopyMask(s.kind) != 0 && !g.copy[k].active && !g.copy[k].done && PlanCopy(g, s.kind, CopyMask(s.kind)) &&
        s.kind == PassKind::kCulling) {
      g.copied_mips_hash = info.mips_hash;
      g.mips_changed_frame = 0;
    }
  }
  for (size_t i = 0; i < s.requests.size(); ++i) {
    const auto it = groups_.find(s.requests[i].first);
    if (it == groups_.end()) continue;
    Group& g = it->second;
    const uint32_t status = record.request_status[i];
    if (s.kind != PassKind::kBase && s.kind != PassKind::kShadowMesh) {
      CopyRequest& r = g.copy[k];
      if (r.ticket != s.requests[i].second || !r.active || r.done) continue;  // an earlier request, or known
      if (status == survey::kCopied || status == survey::kAlreadyDone) {
        ++stats_.copies_done;
        // The table can change between planning and the pass that actually copies it. Its survey saw the
        // same descriptors as Copy. A later list that found the ticket already written cannot tell us this.
        if (status == survey::kCopied && k == kC && (r.mask & kMipsMask) &&
            record.request_element[i] < survey::kElements) {
          g.copied_mips_hash = record.elements[record.request_element[i]].mips_hash;
          g.mips_verified = true;
          g.mips_changed_frame = 0;
        }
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
    if (n.stage != Stage::kDecode || n.decode.mode != 2 || n.decode.ticket != s.requests[i].second) continue;
    if (status == survey::kResidencyChanged) {  // (its culling survey's record was not read)
      ResidencyLost(g, 0);
      continue;
    }
    if (status != survey::kCopied && status != survey::kAlreadyDone) continue;
    if (status == 1) {
      n.uv_less = !s.texcoords;
      memcpy(n.decode_counters, record.request_counters[i], sizeof(n.decode_counters));
      if (n.decode.wind_map) {
        const auto& v = record.vertices[i];
        n.wind_mapped = v.WallMapMatches() && !n.decode_counters[4] && !n.decode_counters[5];
        decode_notes_.push_back("Wind map at present " + std::to_string(s.frame) + " via " + PassName(s.kind) +
                                " triangles " + std::to_string(v.inverted_first) + " checks " + Hex(v.first_end) + " " +
                                Hex(v.end) + " " + Hex(v.first_hash) + " " + Hex(v.verified_uvs) +
                                (n.wind_mapped ? " verified." : " rejected."));
      }
      if (settings_.inspect_views) {
        const uint32_t element = record.request_element[i];
        const auto info = s.views && element < survey::kElements
                              ? settings_.inspect_views->Describe(*s.views, element, record.vertices[i],
                                                                  record.elements[element].count[4])
                              : "no snapshot";
        if (decode_notes_.size() < 1024)
          decode_notes_.push_back(
              "Mesh views " + Hex(g.fingerprint) + " at present " + std::to_string(s.frame) + " " + PassName(s.kind) +
              " element " + std::to_string(element) + " stored " + std::to_string(n.decode_counters[2]) + " stale " +
              std::to_string(n.decode_counters[4]) + " " + info +
              (s.owned_uv ? std::string(survey::OwnedUvsInVideoMemory() ? " owned-video " : " owned-system ") +
                                std::to_string(record.vertices[i].verified_uvs)
               : settings_.owned_uv ? " inspect-only"
                                    : ""));
        else ++decode_notes_dropped_;
      }
      if (gpu_crash::DredOn() && (s.requests.size() == survey::kMaxRequests || n.decode.entry_count >= 8192)) {
        const auto grid = survey::GridFor(n.decode.entry_count);
        char line[256];
        snprintf(line, sizeof(line),
                 "Decode match %s at present %llu, %s element %u, request #%zu of %zu, entries %u grid %ux%u, "
                 "stored %u stale %u.",
                 Hex(g.fingerprint).c_str(), static_cast<unsigned long long>(s.frame), PassName(s.kind),
                 record.request_element[i], i, s.requests.size(), n.decode.entry_count, grid.x, grid.y,
                 n.decode_counters[2], n.decode_counters[4]);
        if (decode_notes_.size() < 256) decode_notes_.emplace_back(line);
        else ++decode_notes_dropped_;
      }
    } else {
      ++stats_.decodes_unchecked;  // the record of the dispatch that ran it was not read before this one
    }
    work_words_.Give(n.decode.status_word, frame_);
    n.decode.status_word = kNoWord;
    work_alloc_.Free(n.uv_stage, frame_);
    n.uv_stage = Range{};
    ++stats_.decodes_done;
    if (status == 1 && s.kind == PassKind::kShadowMesh) ++stats_.shadow_decodes;
    if (n.decode_counters[4] != 0) {
      // Build 3 (7c): stale, so dropped before any BLAS is built from it; the group is copied and cut again (the
      // generation in use, if any, stays).
      ++stats_.stale_decodes;
      stats_.stale_triangles += n.decode_counters[4];
      stats_.sized_past_meshlet += n.decode_counters[5];
      if (guard_notes_ < kGuardNotesPerWindow || n.decode_counters[5] != 0) {
        ++guard_notes_;
        char line[512];
        snprintf(line, sizeof(line),
                 "Guard: group %s's decode found %u of its triangles stale (a meshlet whose triangle count or vertices "
                 "are not what its cut and sizes saw: the game's mesh pool changed as it streamed; %u entries sized "
                 "past one meshlet, left unwritten: the arena's sizes not this cut's); that %s is dropped, the group "
                 "copied and cut again.",
                 Hex(g.fingerprint).c_str(), n.decode_counters[4], n.decode_counters[5],
                 g.active.stage == Stage::kComplete ? "rebuild" : "first generation");
        Note(line);
      }
      FreeGeneration(n);
      g.redo_copy = true;
      continue;
    }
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

void Manager::Impl::ProcessCut(uint32_t slot, Slot& s, const uint8_t* bytes) {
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
    // Only a pass with texture coordinates justifies decoding an unchanged
    // cut again. Shadow-only groups still track finer cuts.
    const bool upgrade =
        a.uv_less && DecodeBatches::Recent(frame_, g.uv_seen, settings_.survey_every, kSurveyReadFrames);
    n.changed.assign(meshes, 0);
    uint32_t changed = 0, finer = 0, coarser = 0;
    for (uint32_t m = 0; m < meshes; ++m) {
      if (!upgrade && m < a.cut.size() && n.cut[m] == a.cut[m]) continue;
      n.changed[m] = 1;
      ++changed;
      if (m >= a.cut.size()) continue;
      const float now = Float(n.cut[m].limit), before = Float(a.cut[m].limit);
      if (now < before) ++finer;
      else if (now > before) ++coarser;
    }
    const bool take = g.take_coarser;
    if (changed == 0) {  // the mips that changed do not change the cut: keep the generation in use
      ++stats_.rebuilds_unchanged;
      g.cuts.Note(g.copied_mips_hash, CutHistory::Match::kSame, g.mips_verified);
      g.coarser_frame = 0;  // (the game's cut is the one in use again: none stands coarser)
      g.take_coarser = false;
      FreeGeneration(n);
      return;
    }
    // Session 110: only coarser (the game streamed mips out). The generation in use stays, its finer meshes there when
    // the view comes back; PlanRebuilds takes the cut once it has stood coarsen_frames, or memory runs short.
    if (coarser == changed && !upgrade && !take && settings_.coarsen_frames != 0) {
      ++stats_.rebuilds_held;
      g.cuts.Note(g.copied_mips_hash, CutHistory::Match::kCoarser, g.mips_verified);
      if (g.coarser_frame == 0) g.coarser_frame = frame_;
      FreeGeneration(n);
      return;
    }
    // If the old generation lacked UVs, no reused prefab may inherit
    // missing coordinates when a textured pass wins this new ticket.
    if (a.uv_less) std::fill(n.changed.begin(), n.changed.end(), uint8_t{1});
    stats_.meshes_finer += finer;
    stats_.meshes_coarser += coarser;
    stats_.coarsenings += take && coarser == changed;
    g.coarser_frame = 0;
  } else {
    char line[256];
    snprintf(line, sizeof(line),
             "Group %s cut: %u meshes, %u meshlets (meshes that did not fit %u, with a bad reference %u, deepest "
             "stack %u).",
             Hex(g.fingerprint).c_str(), meshes, counters[0], counters[1], counters[2], counters[3]);
    Note(line);
  }
  n.cut_frame = frame_;
  if (a.stage != Stage::kComplete && !g.first_size) g.first_size = frame_;
  Enter(n, Stage::kSize);
}

void Manager::Impl::ProcessBlas(Slot& s, const uint8_t* bytes) {
  FinishCompactions(s, true);
  std::vector<uint64_t> touched;
  for (size_t i = 0; i < s.builds.size(); ++i) {
    const BlasBuild& b = s.builds[i];
    const auto it = groups_.find(b.fingerprint);
    if (it == groups_.end()) continue;
    Generation& n = it->second.next;
    if (n.serial != b.serial || n.stage != Stage::kBuild || b.prefab >= n.prefabs.size() ||
        n.prefabs[b.prefab] != PrefabState::kRecorded)
      continue;
    n.prefabs[b.prefab] = PrefabState::kBuilt;
    --n.unbuilt;
    uint64_t takes = 0;  // compacted, where an eighth or more is gained
    if (settings_.compact && i < kMostSizes) memcpy(&takes, bytes + kSizesAt + 8 * i, sizeof(takes));
    if (takes != 0 && takes * 8 <= uint64_t{n.blas[b.prefab].bytes} * 7) {
      n.compact[b.prefab] = static_cast<uint32_t>((takes + 255) & ~uint64_t{255});
      ++n.to_compact;
    }
    if (touched.empty() || touched.back() != b.fingerprint) touched.push_back(b.fingerprint);
  }
  for (const uint64_t fp : touched) {
    const auto it = groups_.find(fp);
    if (it == groups_.end()) continue;
    const Generation& n = it->second.next;
    if (n.stage == Stage::kBuild && n.planned && n.unbuilt == 0) Swap(it->second);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// For tests

uint32_t Manager::Impl::RecordsOf(uint64_t fingerprint) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.active.records_masks == kNoWord) return kNoWord;
  return it->second.active.records.offset / 8;
}

bool Manager::Impl::CutOf(uint64_t fingerprint, CutView* view) {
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

bool Manager::Impl::SoupOf(uint64_t fingerprint, std::vector<uint32_t>* mesh_first,
                           std::vector<uint32_t>* mesh_triangles) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.active.stage != Stage::kComplete) return false;
  const Generation& a = it->second.active;
  mesh_first->clear();
  for (const uint32_t base : a.bases) mesh_first->push_back(a.soup.empty() ? 0 : a.decode.soup.At(base));
  *mesh_triangles = a.triangles;
  return true;
}

bool Manager::Impl::GroupOf(uint64_t fingerprint, GroupView* view) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end()) return false;
  const Group& g = it->second;
  view->serial = g.active.stage == Stage::kComplete ? g.active.serial : 0;
  view->building = g.next.stage != Stage::kNone ? g.next.serial : 0;
  view->prefabs = g.prefabs;
  view->blas = g.active.blas_addresses;
  view->has_origin = g.has_origin;
  memcpy(view->origin, g.origin, sizeof(view->origin));
  for (int k = 0; k < kPassKinds; ++k) view->found_ago[k] = g.found_frame[k] == 0 ? ~0ull : frame_ - g.found_frame[k];
  view->absent = g.absent;
  view->fit_drawn = g.fit_drawn;
  view->named = g.named;
  uint64_t drawn = 0;
  for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
  view->drawn_ago = drawn == 0 ? ~0ull : frame_ - drawn;
  view->named_ago = g.named_frame == 0 ? ~0ull : frame_ - g.named_judged;
  return true;
}

bool Manager::Impl::CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes) {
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

bool Manager::Impl::MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.masks.table.bytes == 0) return false;
  *table = it->second.masks.table.offset;
  *slots = it->second.masks.slots;
  return true;
}

bool Manager::Impl::AlbedoOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* tiles) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  if (it == groups_.end() || it->second.albedo.table.bytes == 0) return false;
  *table = it->second.albedo.table.offset;
  *tiles = it->second.albedo.slots;
  return true;
}

bool Manager::Impl::Ready(uint64_t fingerprint) {
  std::lock_guard lock(mutex_);
  const auto it = groups_.find(fingerprint);
  return it != groups_.end() && it->second.active.stage == Stage::kComplete;
}

size_t Manager::Impl::group_count() {
  std::lock_guard lock(mutex_);
  return groups_.size();
}

uint32_t Manager::Impl::kept_groups() {
  std::lock_guard lock(mutex_);
  return kept_groups_;
}

uint32_t Manager::Impl::absent_groups() {
  std::lock_guard lock(mutex_);
  uint32_t n = 0;
  for (const auto& [fp, g] : groups_) n += g.absent;
  return n;
}

void Manager::Impl::NoteFit(const FitJudgement& j) {
  std::lock_guard lock(mutex_);
  if (j.record == last_fit_record_) return;  // read already (no judgement since)
  last_fit_record_ = j.record;
  last_verdict_ = j.verdict;
  ++stats_.fit_read;
  // Its frame in ours: it was judged a few frames ago, and kept its frame's low 32 bits.
  const uint64_t judged = frame_ - static_cast<uint32_t>(static_cast<uint32_t>(frame_) - j.frame);
  const bool dropped = j.verdict != 0 && judged > last_unfit_ + kDropQuiet;  // noted below, with what it names
  if (j.verdict != 0) {
    last_unfit_ = std::max(last_unfit_, judged);
  } else {
    // (a) Drawn where ours fit: drawn in the frame judged, as the base pass's surveys recorded in it found (or, when
    // none was, in the last frame before it whose were, up to kDrawnWindow before), with every judgement read from
    // kDrawnMargin frames before that frame on fitting. By the frames recorded, not those a find was read in: while a
    // watch runs the base pass finds a group drawn every frame, each read later than the judgement of its frame, and
    // the pause menu's stage, first drawn in the menu's first frame, is found while the judgements before the menu are
    // still being read.
    uint64_t at = 0;
    for (const uint64_t f : surveyed_)
      if (f != 0 && f <= judged && f + kDrawnWindow >= judged) at = std::max(at, f);
    if (at != 0 && last_unfit_ + kDrawnMargin < at)
      for (auto& [fp, g] : groups_)
        if (!g.fit_drawn && std::find(std::begin(g.drawn_at), std::end(g.drawn_at), at) != std::end(g.drawn_at))
          g.fit_drawn = true;
  }
  // (b) The groups it names, by the layout of the scene it traced: one never so marked starts a watch (the base pass
  // surveyed every frame from the next) or makes it go on. If our scene does not fit the view (verdict != 0) and a
  // previously fit_drawn group is named on >= 4 fit-grid rows (e.g. a sub-zone culled when entering an interior),
  // allow it to be watched too so it can leave if the game truly stopped drawing it.
  const Layout& l = layouts_[j.serial % kLayouts];
  if (j.serial != 0 && l.serial == j.serial && j.names != nullptr) {
    std::unordered_map<uint64_t, uint32_t> row_hits;
    uint32_t fit_drawn_active = 0;
    uint32_t active_row_hits = 0;
    if (j.verdict != 0) {
      for (uint32_t r = 0; r < j.count; ++r) {
        uint32_t first = 0;
        if (const uint64_t fp = l.GroupAt(j.names[r], &first); fp != 0) ++row_hits[fp];
      }
      // Only allow overriding fit_drawn during real gameplay when actively-drawn world groups fit the game's depth
      // (never during a pause/options menu where the world is hidden or a global depth mismatch where actively-drawn
      // groups are themselves nearer than the game's depth buffer).
      for (const auto& [fp, gg] : groups_) {
        if (gg.absent) continue;
        uint64_t drawn = 0;
        for (const uint64_t f : gg.drawn_at) drawn = std::max(drawn, f);
        if (drawn >= judged) {
          if (gg.fit_drawn) ++fit_drawn_active;
          if (const auto hit = row_hits.find(fp); hit != row_hits.end()) active_row_hits += hit->second;
        }
      }
      // A drop's note (session 109: it took three test builds to learn that a one-frame drop on a run was a palm's
      // frond 4 cm from the camera): what the judgement named, most rows first, where its rays met that and how far
      // the game shows there, and what we know of its group.
      if (dropped) {
        struct Met {
          uint32_t instance = 0, rows = 0;
          float met = 0, shown = 0;
        };
        std::vector<Met> met;
        uint32_t unnamed = 0;
        for (uint32_t r = 0; r < j.count; ++r) {
          const uint32_t i = j.names[r];
          if (i >= l.environment) {
            ++unnamed;
            continue;
          }
          auto it = std::find_if(met.begin(), met.end(), [&](const Met& m) { return m.instance == i; });
          if (it == met.end()) it = met.insert(met.end(), Met{i});
          ++it->rows;
          if (j.met != nullptr && j.met[2 * r] > 0 && (it->met == 0 || j.met[2 * r] < it->met)) {
            it->met = j.met[2 * r];
            it->shown = j.met[2 * r + 1];
          }
        }
        std::sort(met.begin(), met.end(), [](const Met& a, const Met& b) { return a.rows > b.rows; });
        std::string line = "The view of frame " + std::to_string(judged) + " stopped fitting. Of its " +
                           std::to_string(j.count) + " rows " + std::to_string(unnamed) +
                           " name nothing of the environment's. Scene " + std::to_string(j.serial) + " had " +
                           std::to_string(l.environment) + " environment and " + std::to_string(l.draws) +
                           " character and prop instances. At the light draw " + std::to_string(l.waiting) +
                           " sections waited for builds and " + std::to_string(l.no_room) + " draws had no room";
        for (size_t k = 0; k < met.size() && k < 3; ++k) {
          const Met& m = met[k];
          line += "; " + std::to_string(m.rows) + " name instance " + std::to_string(m.instance);
          uint32_t first = 0;
          if (const uint64_t fp = l.GroupAt(m.instance, &first); fp != 0) {
            line += " (group " + Hex(fp) + "'s " + std::to_string(m.instance - first);
            if (const auto g = groups_.find(fp); g != groups_.end()) {
              uint64_t drawn = 0;
              for (const uint64_t f : g->second.drawn_at) drawn = std::max(drawn, f);
              line += g->second.absent      ? ", out of our scene"
                      : g->second.fit_drawn ? ", drawn where ours fit"
                                            : ", never drawn where ours fit";
              if (drawn >= judged) line += ", found drawn since";
              else if (drawn != 0) line += ", last found drawn " + std::to_string(judged - drawn) + " frames before";
            }
            line += ")";
          }
          if (m.met > 0) {
            char where[96];
            snprintf(where, sizeof(where), ", met %.1f cm from the camera where the game shows %.1f cm", m.met,
                     m.shown);
            line += where;
          }
        }
        Note(line + ".");
      }
    }
    for (uint32_t r = 0; r < j.count; ++r) {
      const uint32_t i = j.names[r];
      uint32_t first = 0;
      const uint64_t fp = l.GroupAt(i, &first);
      if (fp == 0) continue;  // none (0xFFFFFFFF), or past the environment's
      ++stats_.fit_names;
      const auto it = groups_.find(fp);
      if (it == groups_.end()) continue;
      Group& g = it->second;
      ++g.named;
      if (g.absent) continue;
      const bool heavy_unfit = j.verdict != 0 && fit_drawn_active >= 2 && active_row_hits < 4 && row_hits[fp] >= 4;
      if (g.fit_drawn && !heavy_unfit) continue;
      // Not where the base pass is known to have drawn it in the frame judged or since: our surface nearer than the
      // game's own there says nothing of the game's drawing it no more (and once out of view it would make a group
      // that only went out of view leave: build 50 keeps those).
      uint64_t drawn = 0;
      for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
      if (drawn >= judged) continue;
      if (frame_ > watch_until_) watch_from_ = frame_;
      watch_until_ = frame_ + kWatchFrames;
      // It counts only where the base pass's surveys of the frame judged were read and did not find it (a frame not
      // surveyed, as before a watch, may be the last the game drew it in).
      if (std::find(std::begin(surveyed_), std::end(surveyed_), judged) == std::end(surveyed_)) continue;
      if (g.fit_drawn && heavy_unfit) g.fit_drawn = false;
      g.named_frame = frame_;
      g.named_judged = judged;
      g.named_instance = i;
    }
  }
  // (c) Once the watch has run kAbsentFrames (a group the game draws has been found within frames since), each group
  // named during it that the base pass has not found for as long leaves our scene: named once is enough (where every
  // point is nearer, one a row of them is named: a group few rays meet is named seldom).
  if (frame_ > watch_until_ || frame_ - watch_from_ < kAbsentFrames) return;
  for (auto& [fp, g] : groups_) {
    if (g.fit_drawn || g.absent || g.named_frame == 0 || g.named_frame < watch_from_) continue;
    // Drawn again since its naming, the naming says nothing more (then gone out of view, it stays: build 50).
    uint64_t drawn = 0;
    for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
    if (g.named_judged <= drawn) continue;
    const uint64_t b = g.drawn_frame;
    if (b != 0 && frame_ - b <= kAbsentFrames) continue;
    g.absent = true;
    g.absent_from = 0;
    ++stats_.groups_absent;
    Note("Group " + Hex(g.fingerprint) + " left our scene: the game has drawn it " +
         (b == 0 ? std::string("never") : "last " + std::to_string(frame_ - b) + " frames ago") +
         ", and our rays met it in the view nearer than the game's depth (judged " +
         std::to_string(frame_ - g.named_judged) + " frames ago, instance " + std::to_string(g.named_instance) +
         "); never drawn in a view ours fit.");
  }
}

// The group an environment instance is of (0: none, or its scene is not read back yet), and that group's first.
uint64_t Manager::Impl::Layout::GroupAt(uint32_t instance, uint32_t* first) const {
  const auto at = std::upper_bound(groups_at.begin(), groups_at.end(), instance,
                                   [](uint32_t v, const std::pair<uint32_t, uint64_t>& e) { return v < e.first; });
  if (instance >= environment || at == groups_at.begin()) return 0;
  *first = std::prev(at)->first;
  return std::prev(at)->second;
}

void Manager::Impl::NoteShot(uint32_t view_frame) {
  std::lock_guard lock(mutex_);
  if (view_frame == shot_frame_) return;  // (each of the frame's lists tells it)
  shot_frame_ = view_frame;
  ++shot_;
}

uint32_t Manager::Impl::NoteCut() {
  std::lock_guard lock(mutex_);
  ++stats_.camera_cuts;
  const uint64_t since = last_cut_;  // the view the cut ends began with the cut before (its first frame's, recorded)
  last_cut_ = frame_;
  if (last_fit_record_ == ~0ull || last_verdict_ == 0) return 0;  // no judgement read yet, or the view before fit
  uint32_t left = 0;
  for (auto& [fp, g] : groups_) {
    if (g.fit_drawn || g.absent || g.active.stage != Stage::kComplete) continue;
    uint64_t drawn = 0;
    for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
    if (drawn == 0 || drawn + 1 < since) continue;  // not drawn in the view the cut ends
    g.absent = true;
    g.absent_from = frame_ + 2;  // the run's next frame draws it still (NoteCutGoesOn)
    ++stats_.groups_absent;
    ++stats_.groups_cut;
    ++left;
    Note("Group " + Hex(g.fingerprint) + " left our scene at a camera cut: the base pass drew it " +
         std::to_string(frame_ - drawn) + " frames before, never in a view ours fit.");
  }
  return left;
}

void Manager::Impl::NoteCutGoesOn() {
  std::lock_guard lock(mutex_);
  for (auto& [fp, g] : groups_)
    if (g.absent && g.absent_from != 0) g.absent_from = std::max(g.absent_from, frame_ + 2);
}

void Manager::Impl::SetKeep(uint32_t unseen_frames, uint32_t free_percent) {
  std::lock_guard lock(mutex_);
  settings_.keep_unseen_frames = unseen_frames;
  settings_.keep_free_percent = free_percent;
}

void Manager::Impl::SetCoarsenFrames(uint32_t frames) {
  std::lock_guard lock(mutex_);
  settings_.coarsen_frames = frames;
}

void Manager::Impl::SetLeastSize(uint32_t percent) {
  std::lock_guard lock(mutex_);
  least_size_scale_ = percent / 100.0f;
}

}  // namespace ff7rt::capture
