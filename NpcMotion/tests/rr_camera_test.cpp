// SPDX-License-Identifier: MIT
#include "rr_camera.hpp"

#include <cstdio>
#include <limits>

int main() {
  using namespace npcmotion::rr;
  int failures = 0;
  const auto check = [&](bool ok, const char* name) {
    if (!ok) {
      std::printf("FAIL %s\n", name);
      ++failures;
    }
  };
  Matrices a{}, b{};
  float entries, translation;
  const auto same = [&] { return SameCamera(a, b, &entries, &translation); };
  check(same(), "matching cameras");
  b.world_to_view[12] = 0.1f;
  b.view_to_clip[5] = 1e-4f;
  check(same() && translation == 0.1f && entries == 1e-4f, "inclusive thresholds");
  b.world_to_view[14] = -0.101f;
  check(!same(), "translation");
  b = a;
  b.world_to_view[0] = 0.00011f;
  check(!same(), "rotation");
  b = a;
  b.view_to_clip[12] = 0.001f;
  check(!same(), "projection");
  b = a;
  b.view_to_clip[3] = std::numeric_limits<float>::quiet_NaN();
  check(!same(), "invalid projection");
  b = a;
  a.world_to_view[15] = std::numeric_limits<float>::infinity();
  check(!same(), "invalid transform");
  b.world_time = 1;
  check(StoodStill(a, b), "clock unavailable");
  a.world_time = 1.25f;
  check(StoodStill(a, b), "clock threshold");
  a.world_time = 1.26f;
  check(!StoodStill(a, b) && !StoodStill(b, a), "elapsed time in either direction");
  if (!failures) std::puts("all checks passed");
  return failures != 0;
}
