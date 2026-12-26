// A method of a COM class with ours in its place: the class's table of methods lies in its module's read-only data, and
// the method's slot there gets our function, so that every object of the class calls it.
// It is put back as the add-on unloads: ReShade unloads its add-ons with the game's first device, which the game makes
// only to destroy it, and a slot left behind would call into a module that is gone.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstddef>
#include <mutex>

#include "common/game_code.hpp"

namespace ff7r {

template <typename Function>
class MethodHook {
 public:
  constexpr MethodHook() = default;
  MethodHook(const MethodHook&) = delete;
  MethodHook& operator=(const MethodHook&) = delete;

  // Puts `ours` into the class of `object`, `slot` methods into its interface. Once: the class has it from then on.
  bool Put(void* object, size_t slot, Function ours) {
    if (put_.load(std::memory_order_acquire)) return true;
    const std::lock_guard lock(mutex_);
    if (put_.load(std::memory_order_relaxed)) return true;
    if (object == nullptr) return false;
    void** const at = *static_cast<void***>(object) + slot;
    original_ = reinterpret_cast<Function>(*at);  // first: a call may come through ours at once
    if (!game_code::WritePointer(at, reinterpret_cast<void*>(ours))) return false;
    at_ = at;
    ours_ = ours;
    put_.store(true, std::memory_order_release);
    return true;
  }

  // The class's own method again, unless another hook has been put over ours since.
  void Remove() {
    const std::lock_guard lock(mutex_);
    if (!put_.load(std::memory_order_relaxed)) return;
    if (*at_ == reinterpret_cast<void*>(ours_)) game_code::WritePointer(at_, reinterpret_cast<void*>(original_));
    put_.store(false, std::memory_order_release);
  }

  Function original() const { return original_; }
  bool put() const { return put_.load(std::memory_order_acquire); }

 private:
  std::mutex mutex_;
  std::atomic<bool> put_{false};
  void** at_ = nullptr;
  Function ours_ = nullptr;
  Function original_ = nullptr;
};

}  // namespace ff7r
