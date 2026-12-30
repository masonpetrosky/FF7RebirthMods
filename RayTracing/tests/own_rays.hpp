// The light with no memory of what moves and no ray in common, for the tests that compare two pictures of the same
// rays: a cell's light is the mean of the pictures before (src/indirect/moving_cells.hlsli), so the second would never
// be the first's equal; and a pixel that shares another's ray shows that one's light. SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>

#include "indirect/probes.hpp"

namespace ff7rt::test {

constexpr uint32_t kOwnRays = 1024;  // probes::SetBounceTest's bit: every hit on what moves pays for itself
constexpr uint32_t kPairs = 1;       // probes::SetSceneryPairs' way in play

// As long as this lives.
class OwnRays {
 public:
  OwnRays() { Set(kOwnRays, 0); }
  ~OwnRays() { Set(0, kPairs); }
  OwnRays(const OwnRays&) = delete;
  OwnRays& operator=(const OwnRays&) = delete;

 private:
  static void Set(uint32_t bits, uint32_t pairs) {
    probes::SetSceneryPairs(pairs);
    probes::SetBounceTest(bits);
    probes::SetBounceCache(true, true);
  }
};

}  // namespace ff7rt::test
