// A method of a COM class with ours in its place: the class's table of methods lies in its module's read-only data, and
// the method's slot there gets a forwarding entry, so that every object of the class calls us. ReShade unloads
// add-ons with the game's first device. A later hook can still hold our entry when our module is gone.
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
    if (object == nullptr || ours == nullptr) return false;
    if (put_.load(std::memory_order_acquire)) return true;
    const std::lock_guard lock(mutex_);
    if (put_.load(std::memory_order_relaxed)) return true;
    void** const at = *static_cast<void***>(object) + slot;
    void* const previous = std::atomic_ref<void*>(*at).load();
    if (previous == nullptr || previous == reinterpret_cast<void*>(ours)) return false;
    if (!game_code::MakeMethodEntry(reinterpret_cast<void*>(ours), &entry_, false)) return false;
    original_.store(reinterpret_cast<Function>(previous), std::memory_order_release);
    if (!entry_.Publish(at, previous)) return false;
    at_ = at;
    put_.store(true, std::memory_order_release);
    return true;
  }

  // Retire even a saved copy of our entry. Restore the class slot only where we still own it.
  void Remove() {
    const std::lock_guard lock(mutex_);
    if (!put_.load(std::memory_order_relaxed)) return;
    void* const previous = reinterpret_cast<void*>(original());
    entry_.ForwardTo(previous);
    game_code::ReplacePointer(at_, entry_.code, previous);
    put_.store(false, std::memory_order_release);
  }

  Function original() const { return original_.load(std::memory_order_acquire); }
  bool put() const { return put_.load(std::memory_order_acquire); }

 private:
  std::mutex mutex_;
  std::atomic<bool> put_{false};
  void** at_ = nullptr;
  game_code::MethodEntry entry_;
  std::atomic<Function> original_{nullptr};
};

}  // namespace ff7r
