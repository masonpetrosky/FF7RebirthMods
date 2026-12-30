// A long-lived swap chain disappearing arms the stuck-exit fallback. A new
// runtime invalidates even work that has already left the alarm queue.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>

namespace ff7r {

class RuntimeWatch {
 public:
  using Clock = std::chrono::steady_clock;

  void Attach(Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    armed_.store(0);
    if (runtimes_++ == 0) since_ = now;
  }

  uint64_t Detach(Clock::time_point now = Clock::now()) {
    std::lock_guard lock(mutex_);
    if (!runtimes_ || --runtimes_) return 0;
    // A short-lived device can appear during startup before the game has a window.
    if (now - since_ > std::chrono::seconds(30)) ran_ = true;
    if (!ran_) return 0;
    armed_.store(++generation_);
    return generation_;
  }

  // The exception handler may run while a lifecycle callback owns the mutex.
  bool Armed() const { return armed_.load() != 0; }
  bool Current(uint64_t ticket) const { return ticket && ticket == armed_.load(); }

  template <class HasWindow, class End>
  void Finish(uint64_t ticket, HasWindow has_window, End end) {
    if (!Current(ticket) || has_window()) return;
    std::lock_guard lock(mutex_);
    if (Current(ticket)) end();
  }

 private:
  std::mutex mutex_;
  Clock::time_point since_{};
  uint32_t runtimes_ = 0;
  bool ran_ = false;
  uint64_t generation_ = 0;
  std::atomic<uint64_t> armed_{0};
};

}  // namespace ff7r
