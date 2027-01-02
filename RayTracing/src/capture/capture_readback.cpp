// Consume survey, cut and BLAS readbacks and expose snapshots to offline tests.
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
  if (s.kind == PassKind::kBase) history_.Survey(s.frame);
  if (s.staged_foliage && s.kind == PassKind::kBase && (record.wind[3] & 15 & ~foliage_ready_)) {
    foliage_ready_ |= record.wind[3] & 15;
    decode_notes_.push_back("Gongaga wind clips verified " + std::to_string(foliage_ready_) + " at present " +
                            std::to_string(s.frame) + ".");
  }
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
      if (record.lod_scale > 0 && record.least_size > 0 && (g.least_size == 0 || record.least_size <= g.least_size))
        g.lod_scale = record.lod_scale;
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
      if (n.decode.wind_map && g.fingerprint == 0x4f0fe1a4038b8541ull) {
        const auto& v = record.vertices[i];
        if (!n.decode_counters[4] && !n.decode_counters[5]) {
          const uint32_t matches = (v.inverted_first == 0x49cac48a ? 1u : 0u) | (v.first_end == 0x3e4fcab6 ? 2u : 0u) |
                                   (v.end == 0x35c5f1a2 ? 4u : 0u);
          n.foliage_mapped = matches & ~v.first_hash;
        }
        decode_notes_.push_back("Gongaga wind mesh mask " + std::to_string(n.foliage_mapped) + " at present " +
                                std::to_string(s.frame) + " checks " + Hex(v.inverted_first) + " " + Hex(v.first_end) +
                                " " + Hex(v.end) + ".");
      } else if (n.decode.wind_map && g.fingerprint == 0x8d592a035471e927ull) {
        const auto& v = record.vertices[i];
        if (v.inverted_first == 39522 && v.first_end == 0xe1df8a24 && v.end == 0x43ba97aa &&
            v.first_hash == 0x7e21fbda && v.verified_uvs == 0x687629c8 && !n.decode_counters[4] &&
            !n.decode_counters[5])
          n.foliage_mapped = 8;
        decode_notes_.push_back("Gongaga tree wind map " + std::to_string(v.inverted_first) +
                                (n.foliage_mapped ? " verified." : " rejected."));
      } else if (n.decode.wind_map) {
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
  const uint32_t meshes = g.counts[kC][2] + (n.grass_lods ? kGrassExtra : 0);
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

}  // namespace ff7rt::capture
