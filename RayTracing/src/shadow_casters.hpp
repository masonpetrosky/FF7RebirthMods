// Device-local mesh sections observed in the game's shadow depth passes.
// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace ff7rt::addon {

class ShadowCasters {
 public:
  // A base pass can arrive before any shadow pass, including on another worker.
  bool Casts(uint64_t key) const { return !initialized_.load(std::memory_order_acquire) || Contains(key); }

  void Record(uint64_t key) {
    if (Contains(key)) return;
    std::lock_guard lock(mutex_);
    if (!sections_.insert(key).second) return;
    if (!key) {
      zero_.store(true, std::memory_order_release);
    } else {
      for (size_t probe = 0; probe < kProbes; ++probe) {
        auto& slot = table_[Index(key, probe)];
        if (slot.load(std::memory_order_relaxed)) continue;
        slot.store(key, std::memory_order_release);
        break;
      }
    }
    initialized_.store(true, std::memory_order_release);
  }

  size_t Count() const {
    std::lock_guard lock(mutex_);
    return sections_.size();
  }

  // Called after stopping capture for this device. No GPU address survives into the next one.
  void Reset() {
    std::lock_guard lock(mutex_);
    initialized_.store(false, std::memory_order_release);
    sections_.clear();
    zero_.store(false, std::memory_order_release);
    for (auto& slot : table_) slot.store(0, std::memory_order_relaxed);
  }

 private:
  static constexpr size_t kCapacity = 16384;
  static constexpr size_t kProbes = 64;
  static size_t Index(uint64_t key, size_t probe) {
    return (static_cast<size_t>(key ^ (key >> 30)) + probe) & (kCapacity - 1);
  }

  // Keys are only inserted during the device lifetime. A failed insertion
  // leaves a full probe chain, so only full chains need the exact set.
  bool Contains(uint64_t key) const {
    if (!key) return zero_.load(std::memory_order_acquire);
    for (size_t probe = 0; probe < kProbes; ++probe) {
      const uint64_t held = table_[Index(key, probe)].load(std::memory_order_acquire);
      if (held == key) return true;
      if (!held) return false;
    }
    std::lock_guard lock(mutex_);
    return sections_.count(key) != 0;
  }

  mutable std::mutex mutex_;
  std::unordered_set<uint64_t> sections_;
  std::array<std::atomic<uint64_t>, kCapacity> table_{};
  std::atomic<bool> initialized_{false}, zero_{false};
};

}  // namespace ff7rt::addon
