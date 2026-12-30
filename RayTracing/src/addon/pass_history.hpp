// Short-lived cross-pass data. Neither the lifetime of a guide request nor the
// scene copied for a later water draw may extend beyond the owning device.
// SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

namespace ff7rt::addon {
// The diagnostic ring, learned brightness and remaining reporting budget all belong to one device.
template <class Sample, uint32_t Capacity>
struct ProbeHealthHistory {
  Sample before[Capacity]{};
  uint32_t before_count = 0, before_next = 0, after = 0, runs = 0, lines = 0, learnt = 0;
  double usual = 0, usual_ours = 0;

  void Reset() { *this = {}; }
};

// The level shadow pass precedes the cascades. Use the farthest valid fade
// from the last frame that supplied one, falling back to the observed default.
class CascadeHistory {
 public:
  struct Fade {
    float from = 0, by = 0;
  };
  static_assert(sizeof(Fade) == 2 * sizeof(float));
  void Observe(Fade fade) {
    if (!(fade.from > 0 && fade.from < 1e6f && fade.by > 0 && fade.by <= 1)) return;
    std::lock_guard lock(mutex_);
    if (fade.from > pending_.from) pending_ = fade;
  }
  Fade Take() {
    std::lock_guard lock(mutex_);
    if (pending_.from > 0) last_ = pending_;
    pending_ = {};
    return last_;
  }
  void Reset() {
    std::lock_guard lock(mutex_);
    last_ = kDefault;
    pending_ = {};
  }

 private:
  static constexpr Fade kDefault{3650, 1.0f / 1350};
  std::mutex mutex_;
  Fade pending_{}, last_ = kDefault;
};

class GuideDemand {
 public:
  static constexpr unsigned kDraws = 8;
  void Request() { remaining_.store(kDraws, std::memory_order_relaxed); }
  bool NextDraw() {
    draws_.fetch_add(1, std::memory_order_relaxed);
    auto left = remaining_.load(std::memory_order_relaxed);
    while (left && !remaining_.compare_exchange_weak(left, left - 1, std::memory_order_relaxed)) {
    }
    return left != 0;
  }
  uint64_t Draws() const { return draws_.load(std::memory_order_relaxed); }
  // Diagnostic counts span devices. Only outstanding requests expire.
  void Reset() { remaining_.store(0, std::memory_order_relaxed); }

 private:
  std::atomic<unsigned> remaining_{0};
  std::atomic<uint64_t> draws_{0};
};

// The present may advance during recording. A missed scene must explicitly
// invalidate even a recent publication, since its resources can have been recycled.
template <class Inputs>
class SceneInputs {
 public:
  void Publish(const Inputs& data, uint64_t present) {
    std::lock_guard lock(mutex_);
    data_ = data;
    at_ = present;
  }
  void Reset() { Publish({}, 0); }
  Inputs Read(uint64_t present, uint64_t max_age) const {
    std::lock_guard lock(mutex_);
    return at_ && present - at_ <= max_age ? data_ : Inputs{};
  }

 private:
  mutable std::mutex mutex_;
  Inputs data_{};
  uint64_t at_ = 0;
};
}  // namespace ff7rt::addon
