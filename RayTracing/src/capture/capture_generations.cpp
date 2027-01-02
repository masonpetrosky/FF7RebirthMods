// Allocate, advance, swap and retire capture generations and their GPU storage.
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
  if (n.grass_lods && n.triangles.size() == kGrassRuns) {
    char line[192];
    snprintf(line, sizeof(line), "Gongaga grass: %u resident triangles, %u/%u/%u alternate, LOD scale %.2f.",
             n.triangles[kGrassMesh], n.triangles[kGrassCount], n.triangles[kGrassCount + 1],
             n.triangles[kGrassCount + 2], g.lod_scale);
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
    const uint32_t meshes = static_cast<uint32_t>(n.cut.size()), entries = std::max<uint32_t>(n.cut_counters[0], 1);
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
          ((gpu_crash::DredOn() || settings_.inspect_views || settings_.wind_map || settings_.foliage_wind) &&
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
      if (settings_.foliage_wind && g.fingerprint == 0x4f0fe1a4038b8541ull && g.counts[kC][0] == 115357 &&
          g.counts[kC][1] == 27 && (meshes == 27 || meshes == 30) &&
          (n.triangles[7] == 3007 || n.triangles[12] == 8280 || n.triangles[13] == 1466) &&
          work_alloc_.Allocate(12753 * 12, &n.wind_indices))
        n.decode.wind_map = n.wind_indices.offset;
      if (settings_.foliage_wind && g.fingerprint == 0x8d592a035471e927ull && g.counts[kC][0] == 735 &&
          g.counts[kC][1] == 19 && meshes == 38 && n.triangles[30] == 22458 && n.triangles[31] == 17064 &&
          work_alloc_.Allocate(39522 * 12, &n.wind_indices))
        n.decode.wind_map = n.wind_indices.offset;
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
  const size_t count =
      n.grass_lods && g.prefabs.size() == kGrassCount && meshes == kGrassRuns ? kGrassRuns : g.prefabs.size();
  n.prefabs.assign(count, PrefabState::kEmpty);
  n.blas.assign(count, Range{});
  n.blas_addresses.assign(count, 0);
  n.compact.assign(count, 0);
  n.to_compact = 0;
  n.unbuilt = n.unrecorded = n.cursor = 0;
  for (size_t p = 0; p < count; ++p) {
    const auto [first, last] = g.MeshRange(static_cast<uint32_t>(p));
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

}  // namespace ff7rt::capture
