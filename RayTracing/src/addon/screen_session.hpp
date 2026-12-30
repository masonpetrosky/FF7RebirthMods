// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <mutex>
#include <string>

#include "direct/screen_pass.hpp"
#include "lamps/lamps.hpp"

namespace ff7rt::addon {

// One device owns the screen pipelines, render target views and lamp slots.
// Ready is an early-out hint. Check again under the lock before recording.
class ScreenSession {
 public:
  bool Initialize(ID3D12Device* device, std::string* error) {
    std::lock_guard lock(mutex_);
    const bool ok = pass_.Initialize(device, error);
    ready_ = ok;
    return ok;
  }
  void Shutdown() {
    std::lock_guard lock(mutex_);
    ready_ = false;
    pass_.Shutdown();
    patterns_ = {};
  }
  bool Ready() const { return ready_.load(); }
  template <class RecordPass>
  bool Record(RecordPass record) {
    std::lock_guard lock(mutex_);
    return Ready() && record(pass_);
  }
  template <class RecordPattern>
  bool Pattern(const lamps::Lamp& lamp, uint64_t present, RecordPattern record) {
    return Record([&](screen::Pass& pass) { return record(pass, patterns_.Take(lamp, present)); });
  }

 private:
  std::mutex mutex_;
  std::atomic<bool> ready_{false};
  screen::Pass pass_;
  lamps::PatternSlots patterns_;
};

}  // namespace ff7rt::addon
