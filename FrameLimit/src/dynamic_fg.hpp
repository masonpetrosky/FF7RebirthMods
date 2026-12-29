// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>

namespace framelimit {

// Target the lower of three quarters of refresh and 144 Hz. Beyond 144, favour fewer generated
// frames. Even an uncapped fixed mode must leave headroom when Dynamic FG is requested.
constexpr int DynamicTarget(bool enabled, int hz, int limit) {
  if (!enabled || hz <= 1) return 0;
  const int target = hz >= 192 ? 144 : hz * 3 / 4;
  return limit > 0 ? std::min(limit, target) : target;
}

inline int Multiplier(double shown, double rendered) {
  return std::clamp(static_cast<int>(std::lround(shown / rendered)), 1, 6);
}

}  // namespace framelimit
