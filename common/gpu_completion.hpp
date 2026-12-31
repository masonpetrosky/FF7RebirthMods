// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace ff7r::gpu {

// Each recording writes its own completion word. A later list finishing first
// must never release resources still referenced by a missing earlier list.
struct Completion {
  static constexpr uint32_t kSlots = 8;
  uint32_t issued = 0, completed = 0, peak = 0, blocked = 0;

  uint32_t pending[kSlots]{};
  uint32_t outstanding = 0;

  void Poll(const volatile uint32_t* words) {
    completed = issued;
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
      auto& ticket = pending[slot];
      if (!ticket) continue;
      if (words[slot] == ticket) {
        ticket = 0;
        --outstanding;
      } else if (ticket <= completed) {
        completed = ticket - 1;
      }
    }
  }

  // Only the owner of a discarded, never submitted recording may cancel it.
  void Cancel(uint32_t ticket) {
    if (!ticket) return;
    auto& current = pending[(ticket - 1) % kSlots];
    if (current == ticket) {
      current = 0;
      --outstanding;
    }
  }

  // A resource cannot have been referenced by a recording before it was created.
  bool Retired(uint32_t first, uint32_t last) const {
    for (auto ticket : pending)
      if (ticket && first <= ticket && ticket <= last) return false;
    return true;
  }

  // Skip occupied descriptor sets. Never wrap a marker onto an old readback value.
  uint32_t Next() const {
    uint32_t candidate = issued;
    for (uint32_t i = 0; i < kSlots && candidate != UINT32_MAX; ++i) {
      ++candidate;
      if (!pending[(candidate - 1) % kSlots]) return candidate;
    }
    return 0;
  }
  bool Full() const { return !Next(); }
  uint32_t Begin() {
    const auto ticket = Next();
    if (!ticket) {
      ++blocked;
      return 0;
    }
    blocked = 0;
    issued = ticket;
    pending[(ticket - 1) % kSlots] = ticket;
    if (++outstanding > peak) peak = outstanding;
    return ticket;
  }
};

// One strong reference per outstanding recording. Multiple tickets may pin
// the same resource, including across a resize and out-of-order submissions.
template <typename Ref>
struct RecordingPins {
  Ref slots[Completion::kSlots]{};

  void Pin(uint32_t ticket, const Ref& resource) { slots[(ticket - 1) % Completion::kSlots] = resource; }

  void Collect(const Completion& progress) {
    for (uint32_t i = 0; i < Completion::kSlots; ++i)
      if (!progress.pending[i]) slots[i] = Ref{};
  }
};

}  // namespace ff7r::gpu
