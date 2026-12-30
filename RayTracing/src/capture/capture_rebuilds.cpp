// Schedule rebuilds and apply retention settings without recording GPU commands.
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
#include "capture/rebuild_order.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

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
  const auto order = [&](const Group* g) {
    return RebuildOrder(drawn(*g), g->redo_copy, g->mips_changed_frame, g->coarser_frame);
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
