// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>

#include "ray_reconstruction.hpp"

namespace npcmotion::rr {

// The same camera, to what a history can resume at: the matrices' entries within 1e-4 (0.006 degrees), the
// translation within 1 mm. Out, the most either differs by.
inline bool SameCamera(const Matrices& a, const Matrices& b, float* entries, float* translation) {
  *entries = *translation = 0;
  for (int i = 0; i < 16; ++i) {
    if (!std::isfinite(a.world_to_view[i]) || !std::isfinite(b.world_to_view[i]) || !std::isfinite(a.view_to_clip[i]) ||
        !std::isfinite(b.view_to_clip[i]))
      return false;
    const float d = std::fabs(a.world_to_view[i] - b.world_to_view[i]);
    if (i >= 12 && i < 15) *translation = std::max(*translation, d);
    else *entries = std::max(*entries, d);
    *entries = std::max(*entries, std::fabs(a.view_to_clip[i] - b.view_to_clip[i]));
  }
  return *entries <= 1e-4f && *translation <= 0.1f;  // NaN fails
}

// Whether the world's clock stood between two frames, as the pause menu has it: only then is a view as it was left.
// Without a clock it is taken to have stood.
inline bool StoodStill(const Matrices& a, const Matrices& b) {
  return !(a.world_time >= 0) || !(b.world_time >= 0) || std::fabs(b.world_time - a.world_time) <= 0.25f;
}

}  // namespace npcmotion::rr
