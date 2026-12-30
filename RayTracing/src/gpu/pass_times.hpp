// The sun's pass's GPU time, a present at a time (build 3 (7b), after the spikes of sessions 20 and 21, which the log's
// window averages could not tell apart: a few very slow frames, or every frame slower): a log window's count, median,
// slowest and passes over 1 ms; and spikes: a pass slower than kSpikeFloorMs and than kSpikeFactor times the median of
// the kRecent passes before it (once that many are known). A long spike fills the recent passes, so only its first
// frames are spikes: enough to start a check while it lasts. A window keeps at most kWindowMost times for its median
// (its count, slowest and passes over 1 ms count them all).
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

namespace ff7rt {

class PassTimes {
 public:
  static constexpr size_t kRecent = 64, kWindowMost = size_t{1} << 16;
  static constexpr double kSpikeFactor = 4.0, kSpikeFloorMs = 1.0;

  // A pass's time in ms; true when it is a spike.
  bool Add(double ms) {
    bool spike = false;
    if (recent_count_ == kRecent) {
      std::array<double, kRecent> sorted = recent_;
      std::nth_element(sorted.begin(), sorted.begin() + kRecent / 2, sorted.end());
      median_ = sorted[kRecent / 2];
      spike = ms > kSpikeFloorMs && ms > kSpikeFactor * median_;
    }
    recent_[next_] = ms;
    next_ = (next_ + 1) % kRecent;
    recent_count_ = std::min(recent_count_ + 1, kRecent);
    ++window_count_;
    window_over_1ms_ += ms > 1.0;
    window_slowest_ = std::max(window_slowest_, ms);
    if (window_.size() < kWindowMost) window_.push_back(ms);
    return spike;
  }
  // The recent passes' median, as the last Add found it (0 until kRecent are known).
  double median() const { return median_; }

  struct Window {
    size_t count = 0, over_1ms = 0;
    double median = 0, slowest = 0;
  };
  // The passes since the last call.
  Window TakeWindow() {
    Window w;
    w.count = window_count_;
    w.over_1ms = window_over_1ms_;
    w.slowest = window_slowest_;
    if (!window_.empty()) {
      std::nth_element(window_.begin(), window_.begin() + window_.size() / 2, window_.end());
      w.median = window_[window_.size() / 2];
    }
    window_.clear();
    window_count_ = window_over_1ms_ = 0;
    window_slowest_ = 0;
    return w;
  }
  void Clear() { *this = PassTimes{}; }

 private:
  std::array<double, kRecent> recent_ = {};
  size_t recent_count_ = 0, next_ = 0;
  double median_ = 0;
  std::vector<double> window_;
  size_t window_count_ = 0, window_over_1ms_ = 0;
  double window_slowest_ = 0;
};

}  // namespace ff7rt
