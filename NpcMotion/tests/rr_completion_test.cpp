// SPDX-License-Identifier: MIT
#include <cstdio>
#include <memory>

#include "common/gpu_completion.hpp"

// Two delayed lists share the pre-resize allocation. Finishing newer work
// cannot free it, even when the CPU has polled well beyond 32 frames.
bool TestBufferResize() {
  ff7r::gpu::Completion progress;
  ff7r::gpu::RecordingPins<std::shared_ptr<int>> pins;
  uint32_t words[ff7r::gpu::Completion::kSlots]{};
  auto current = std::make_shared<int>(1);
  std::weak_ptr<int> old = current;
  pins.Pin(progress.Begin(), current);
  pins.Pin(progress.Begin(), current);
  current = std::make_shared<int>(2);
  pins.Pin(progress.Begin(), current);
  words[2] = 3;
  words[1] = 2;
  for (int i = 0; i < 1000; ++i) {
    progress.Poll(words);
    pins.Collect(progress);
  }
  if (old.expired() || current.use_count() != 1) return false;
  words[0] = 1;
  progress.Poll(words);
  pins.Collect(progress);
  return old.expired();
}

// A discarded list never writes a marker. Keep its reference until device
// teardown, even if every other slot has completed and been reused.
bool TestAbandonedRecordings() {
  using ff7r::gpu::Completion;
  std::weak_ptr<int> abandoned;
  {
    Completion progress;
    ff7r::gpu::RecordingPins<std::shared_ptr<int>> pins;
    uint32_t words[Completion::kSlots]{};
    auto resource = std::make_shared<int>(1);
    abandoned = resource;
    for (uint32_t i = 0; i < Completion::kSlots; ++i) {
      const auto ticket = progress.Begin();
      if (!ticket) return false;
      pins.Pin(ticket, resource);
    }
    resource.reset();
    for (int i = 0; i < 10000; ++i) {
      progress.Poll(words);
      pins.Collect(progress);
      if (progress.Begin() || abandoned.use_count() != Completion::kSlots) return false;
    }
    words[1] = 2;
    progress.Poll(words);
    pins.Collect(progress);
    const auto next = progress.Begin();
    if (next != Completion::kSlots + 2 || progress.blocked != 0) return false;
    pins.Pin(next, std::make_shared<int>(2));
    progress.Poll(words);
    pins.Collect(progress);
    if (!progress.Full() || abandoned.use_count() != Completion::kSlots - 1 || !pins.slots[1]) return false;
  }
  return abandoned.expired();
}

int main() {
  using ff7r::gpu::Completion;
  Completion progress;
  uint32_t words[Completion::kSlots]{};
  for (uint32_t round = 0; round < 3; ++round) {
    const uint32_t start = progress.completed;
    for (uint32_t i = 0; i < Completion::kSlots; ++i)
      if (progress.Begin() != start + i + 1) return 1;
    if (progress.blocked != 0) return 6;
    for (uint32_t attempt = 1; attempt <= 120; ++attempt)
      if (progress.Begin() || !progress.Full() || progress.blocked != attempt) return 2;
    // Reverse completion with a hole at the oldest slot. Stale words from the prior lap must not count.
    for (uint32_t i = Completion::kSlots - 1; i > 0; --i) {
      words[i] = start + i + 1;
      progress.Poll(words);
      if (progress.completed != start || progress.Full()) return 3;
    }
    words[0] = start + 1;
    progress.Poll(words);
    if (progress.completed != progress.issued || progress.Full()) return 4;
  }
  if (progress.peak != Completion::kSlots) return 5;
  Completion stalled;
  if (stalled.Begin() != 1) return 7;
  for (int i = 0; i < 10000; ++i) {
    const auto ticket = stalled.Begin();
    if (!ticket || (ticket - 1) % Completion::kSlots == 0) return 8;
    words[(ticket - 1) % Completion::kSlots] = ticket;
    stalled.Poll(words);
    if (stalled.Retired(1, ticket) || !stalled.Retired(2, ticket) || stalled.outstanding != 1) return 9;
  }
  Completion exhausted;
  exhausted.issued = UINT32_MAX - 1;
  if (exhausted.Begin() != UINT32_MAX || exhausted.Begin()) return 10;
  if (!TestBufferResize()) return 11;
  if (!TestAbandonedRecordings()) return 12;
  std::puts("RR completion checks passed");
}
