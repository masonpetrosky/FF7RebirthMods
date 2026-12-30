// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace npcmotion::rr {

// Each recording writes its own completion word. A later list finishing first
// must never release resources still referenced by a missing earlier list.
struct Completion {
  static constexpr uint32_t kSlots = 8;
  uint32_t issued = 0, completed = 0, peak = 0, blocked = 0;

  void Poll(const volatile uint32_t* words) {
    while (completed < issued && words[completed % kSlots] == completed + 1) ++completed;
  }
  bool Full() const { return issued - completed >= kSlots || issued == UINT32_MAX; }
  uint32_t Begin() {
    if (Full()) {
      ++blocked;
      return 0;
    }
    blocked = 0;
    ++issued;
    if (issued - completed > peak) peak = issued - completed;
    return issued;
  }
};

}  // namespace npcmotion::rr
