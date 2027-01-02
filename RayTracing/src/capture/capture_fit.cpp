// Apply scene-fit feedback and camera transitions to environment visibility.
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

void Manager::Impl::NoteFit(const FitJudgement& j) {
  std::lock_guard lock(mutex_);
  if (!history_.Find(j.serial)) return;
  // Recover the 64-bit frame from the delayed GPU record.
  const uint64_t judged = frame_ - static_cast<uint32_t>(static_cast<uint32_t>(frame_) - j.frame);
  const auto result = history_.Observe(j.record, j.verdict, judged);
  if (result == SceneHistory::Result::Duplicate) return;
  const bool dropped = result == SceneHistory::Result::Drop;
  ++stats_.fit_read;
  if (!j.verdict) {
    if (const auto at = history_.FittingSurvey(judged))
      for (auto& [fp, g] : groups_)
        if (!g.fit_drawn && std::find(std::begin(g.drawn_at), std::end(g.drawn_at), at) != std::end(g.drawn_at))
          g.fit_drawn = true;
  }
  // (b) The groups it names, by the layout of the scene it traced: one never so marked starts a watch (the base pass
  // surveyed every frame from the next) or makes it go on. If our scene does not fit the view (verdict != 0) and a
  // previously fit_drawn group is named on >= 4 fit-grid rows (e.g. a sub-zone culled when entering an interior),
  // allow it to be watched too so it can leave if the game truly stopped drawing it.
  if (const auto* layout = history_.Find(j.serial); layout && j.names) {
    const auto& l = *layout;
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
      history_.Watch(frame_);
      // It counts only where the base pass's surveys of the frame judged were read and did not find it (a frame not
      // surveyed, as before a watch, may be the last the game drew it in).
      if (!history_.Surveyed(judged)) continue;
      if (g.fit_drawn && heavy_unfit) g.fit_drawn = false;
      g.named_frame = frame_;
      g.named_judged = judged;
      g.named_instance = i;
    }
  }
  // (c) Once the watch has run kAbsentFrames (a group the game draws has been found within frames since), each group
  // named during it that the base pass has not found for as long leaves our scene: named once is enough (where every
  // point is nearer, one a row of them is named: a group few rays meet is named seldom).
  if (!history_.CanCheckAbsence(frame_)) return;
  for (auto& [fp, g] : groups_) {
    if (g.fit_drawn || g.absent || !history_.NamedDuringWatch(g.named_frame)) continue;
    // Drawn again since its naming, the naming says nothing more (then gone out of view, it stays: build 50).
    uint64_t drawn = 0;
    for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
    if (g.named_judged <= drawn) continue;
    const uint64_t b = g.drawn_frame;
    if (b != 0 && frame_ - b <= SceneHistory::kAbsentFrames) continue;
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

void Manager::Impl::NoteShot(uint32_t view_frame) {
  std::lock_guard lock(mutex_);
  if (view_frame == shot_frame_) return;  // (each of the frame's lists tells it)
  shot_frame_ = view_frame;
  ++shot_;
  builds_.NoteShot(settings_.blas_builds_on_cut);
}

uint32_t Manager::Impl::NoteCut() {
  std::lock_guard lock(mutex_);
  ++stats_.camera_cuts;
  uint64_t since;
  if (!history_.Cut(frame_, since)) return 0;
  uint32_t left = 0;
  for (auto& [fp, g] : groups_) {
    if (g.fit_drawn || g.absent || g.active.stage != Stage::kComplete) continue;
    uint64_t drawn = 0;
    for (const uint64_t f : g.drawn_at) drawn = std::max(drawn, f);
    if (!SceneHistory::InEndingShot(drawn, since)) continue;  // not drawn in the view the cut ends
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

}  // namespace ff7rt::capture
