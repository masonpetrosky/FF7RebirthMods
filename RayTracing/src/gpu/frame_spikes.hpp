// Frame-time spikes as the presents show them (the play session of 2026-12-08: "frame time spikes when running
// around", which a log window's averages cannot show): a present later than kFactor times the median of the kRecent
// before it and at least kFloorMs later than it is a spike, kept with what this add-on did in its frame (the caller's
// values: its callbacks' CPU time by kind, the capture's builds and staging). A window gives its presents, spikes and
// slowest present, each value's mean over all its presents (what a frame of ours costs when nothing spikes) and its
// kWorst worst spikes by how much later than the median they came, and its slowest present with its values where
// that was no spike (session 112: frames 10 ms over a 19.5 ms median at a sprint's end, 1.53x it, came and went
// with lights we have no more, and the window showed only that our callbacks took 7 ms in one of its presents). Of a
// long slow stretch only the first kRecent / 2 + 1 presents are spikes (the median follows it then): a stretch is a
// lower frame rate, not a spike.
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

namespace ff7rt {

class FrameSpikes {
 public:
  static constexpr size_t kRecent = 31, kValues = 40, kWorst = 5;
  static constexpr double kFactor = 1.6, kFloorMs = 3.0;
  using Values = std::array<double, kValues>;

  struct Spike {
    double ms = 0, median = 0;  // the present's time since the one before; the median of the kRecent before it
    double at = 0;              // the caller's clock at it
    Values values = {};
    double excess() const { return ms - median; }
  };

  // A present: its time since the one before (ms), the caller's clock, the frame's values. True when it is a spike.
  bool Add(double ms, double at, const Values& values) {
    bool spike = false;
    double median = 0;
    if (recent_count_ == kRecent) {
      std::array<double, kRecent> sorted = recent_;
      std::nth_element(sorted.begin(), sorted.begin() + kRecent / 2, sorted.end());
      median = sorted[kRecent / 2];
      spike = ms > kFactor * median && ms - median >= kFloorMs;
    }
    recent_[next_] = ms;
    next_ = (next_ + 1) % kRecent;
    recent_count_ = std::min(recent_count_ + 1, kRecent);
    ++window_.presents;
    if (ms > window_.slowest) {
      window_.slowest = ms;
      window_.slowest_present.ms = ms;
      window_.slowest_present.median = median;
      window_.slowest_present.at = at;
      window_.slowest_present.values = values;
      window_.slowest_late = spike;
    }
    window_.ms += ms;
    for (size_t i = 0; i < kValues; ++i) {
      window_.mean[i] += values[i];
      window_.most[i] = std::max(window_.most[i], values[i]);
    }
    if (spike) {
      ++window_.spikes;
      window_.excess += ms - median;
      Spike s;
      s.ms = ms;
      s.median = median;
      s.at = at;
      s.values = values;
      // The worst kWorst, the worst first.
      std::vector<Spike>& worst = window_.worst;
      worst.insert(std::upper_bound(worst.begin(), worst.end(), s,
                                    [](const Spike& a, const Spike& b) { return a.excess() > b.excess(); }),
                   s);
      if (worst.size() > kWorst) worst.pop_back();
    }
    return spike;
  }

  struct Window {
    size_t presents = 0, spikes = 0;
    double slowest = 0, ms = 0;  // ms: the presents' times added up; after TakeWindow their mean
    double excess = 0;           // the spikes' time over their medians, added up
    Values mean = {};            // per present
    Values most = {};            // each value's most in one present (a burst of work that made no spike shows here)
    std::vector<Spike> worst;
    Spike slowest_present;      // (its median 0 before kRecent presents are known)
    bool slowest_late = false;  // whether it was a spike (then among `worst`, or later than them all)
  };
  // The presents since the last call.
  Window TakeWindow() {
    Window w = std::move(window_);
    window_ = Window{};
    if (w.presents != 0) {
      w.ms /= static_cast<double>(w.presents);
      for (double& v : w.mean) v /= static_cast<double>(w.presents);
    }
    return w;
  }

 private:
  std::array<double, kRecent> recent_ = {};
  size_t recent_count_ = 0, next_ = 0;
  Window window_;
};

}  // namespace ff7rt
