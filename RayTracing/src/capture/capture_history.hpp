// Delayed GPU judgements refer to scene serials, not to the region currently on screen.
// The capture manager holds its mutex across each operation and any use of a returned layout.
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace ff7rt::capture {

class SceneHistory {
 public:
  static constexpr uint32_t kLayouts = 32;
  static constexpr uint64_t kAbsentFrames = 24;

  struct Layout {
    uint32_t draws = 0;
    uint64_t waiting = 0, no_room = 0;
    uint32_t serial = 0, environment = 0;
    // First instance and fingerprint, in draw order. Empty groups share the following group's start.
    std::vector<std::pair<uint32_t, uint64_t>> groups_at;

    uint64_t GroupAt(uint32_t instance, uint32_t* first) const {
      if (instance >= environment) return 0;
      const auto at = std::upper_bound(groups_at.begin(), groups_at.end(), instance,
                                       [](uint32_t v, const auto& e) { return v < e.first; });
      if (at == groups_at.begin()) return 0;
      *first = std::prev(at)->first;
      return std::prev(at)->second;
    }
  };

  uint32_t Begin(uint32_t environment) {
    if (++serial_ == 0) ++serial_;  // zero means no scene
    auto& layout = layouts_[serial_ % kLayouts];
    layout.serial = serial_;
    layout.environment = environment;
    layout.draws = 0;
    layout.waiting = layout.no_room = 0;
    layout.groups_at.clear();  // Retain capacity across frames.
    return serial_;
  }

  Layout* Find(uint32_t serial) {
    auto& layout = layouts_[serial % kLayouts];
    return serial && layout.serial == serial ? &layout : nullptr;
  }

  void Survey(uint64_t frame) {
    if (surveys_[(next_ + surveys_.size() - 1) % surveys_.size()] == frame) return;
    surveys_[next_++ % surveys_.size()] = frame;
  }
  bool Surveyed(uint64_t frame) const {
    return frame && std::find(surveys_.begin(), surveys_.end(), frame) != surveys_.end();
  }

  // The most recent base survey recorded at or before the judged frame, allowing a
  // margin after a mismatch. GPU readback can deliver a later survey first.
  uint64_t FittingSurvey(uint64_t judged) const {
    uint64_t at = 0;
    for (auto f : surveys_)
      if (f <= judged && judged - f <= kDrawnWindow) at = std::max(at, f);
    return at > last_unfit_ + kDrawnMargin ? at : 0;
  }

  enum class Result { Duplicate, Read, Drop };
  Result Observe(uint64_t record, uint32_t verdict, uint64_t judged) {
    if (record == last_record_) return Result::Duplicate;
    last_record_ = record;
    verdict_ = verdict;
    if (!verdict) return Result::Read;
    const bool dropped = judged > last_unfit_ + kDropQuiet;
    last_unfit_ = std::max(last_unfit_, judged);
    return dropped ? Result::Drop : Result::Read;
  }

  bool Watching(uint64_t frame) const { return frame && frame <= until_; }
  void Watch(uint64_t frame) {
    if (!Watching(frame)) from_ = frame;
    until_ = frame + kWatchFrames;
  }
  bool CanCheckAbsence(uint64_t frame) const { return Watching(frame) && frame >= from_ + kAbsentFrames; }
  bool NamedDuringWatch(uint64_t frame) const { return frame && frame >= from_ && frame <= until_; }

  // A dispatch can precede its survey by one frame. Keep that boundary inclusive.
  static bool InEndingShot(uint64_t drawn, uint64_t since) {
    return drawn != 0 && (drawn >= since || since - drawn == 1);
  }

  // Return the start of the previous shot. Only an unfitted view calls for removal.
  bool Cut(uint64_t frame, uint64_t& since) {
    since = std::exchange(last_cut_, frame);
    return verdict_ != 0;
  }

 private:
  static constexpr uint64_t kDrawnWindow = 64, kDrawnMargin = 16, kWatchFrames = 64, kDropQuiet = 30;
  std::array<Layout, kLayouts> layouts_{};
  std::array<uint64_t, kDrawnWindow> surveys_{};
  uint32_t serial_ = 0, next_ = 0, verdict_ = 0;
  uint64_t last_record_ = ~0ull, last_unfit_ = 0, from_ = 0, until_ = 0, last_cut_ = 0;
};

}  // namespace ff7rt::capture
