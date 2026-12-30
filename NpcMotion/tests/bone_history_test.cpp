// NPC motion decisions without the game, ReShade or a GPU.
// SPDX-License-Identifier: MIT
#include "bone_history.hpp"

#include <cstdio>

int main() {
  using namespace npcmotion::runtime;
  int failures = 0;
  const auto check = [&](bool pass, const char* why) {
    if (!pass) {
      ++failures;
      std::fprintf(stderr, "FAIL: %s\n", why);
    }
  };
  const BoneBuffer a{1, 16}, b{2, 16}, c{1, 32};
  std::atomic<uint64_t> presents{1};
  BoneHistory poses;
  check(!poses.Record(42, presents, true, a, b), "first pose");
  presents += 4;
  check(!poses.Record(42, presents, true, a, b), "generated presents do not advance game frames");
  check(poses.Record(43, presents, true, a, b), "unchanged pose repeats motion");
  check(!poses.Record(43, presents, true, c, b), "different offset is a new pose");
  check(!poses.Record(43, presents, true, c, c), "already bound correctly");
  check(!poses.Record(43, presents, false, b, a), "unresolved draw");
  check(!poses.Record(44, presents, true, b, a), "unresolved buffer never becomes evidence");
  uint64_t count = 0;
  const auto stats = poses.LastFrame(&count);
  check(count == 3 && stats.draws == 4 && stats.fixed == 1 && stats.updated == 1 && stats.same == 1 &&
            stats.unresolved == 1,
        "completed frame statistics");
  check(!poses.Record(45, presents, true, a, b), "only the nearest preceding frame counts");
  check(poses.Record(48, presents, true, a, b), "gaps between drawn frames");
  presents += 49;
  check(!poses.Record(49, presents, true, a, b), "stale memory after a long pause");
  check(!poses.Record(58, presents, true, a, b), "ignore old game frames");
  BoneHistory wrap;
  wrap.Record(UINT32_MAX, presents, true, a, b);
  check(wrap.Record(0, presents, true, a, b), "game frame counter wraps");
  if (!failures) std::puts("bone_history_test: all passed");
  return failures != 0;
}
