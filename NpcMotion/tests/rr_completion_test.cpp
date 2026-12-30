// SPDX-License-Identifier: MIT
#include "rr_completion.hpp"

#include <cstdio>

int main() {
  using npcmotion::rr::Completion;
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
      if (progress.completed != start || !progress.Full()) return 3;
    }
    words[0] = start + 1;
    progress.Poll(words);
    if (progress.completed != progress.issued || progress.Full()) return 4;
  }
  if (progress.peak != Completion::kSlots) return 5;
  std::puts("RR completion checks passed");
}
