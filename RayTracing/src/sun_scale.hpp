// What the game leaves of its sun's light (sun_scale.hlsli has the rule), as the View has it on the CPU: for the log,
// and for the sun our bounced light meets. Within the region it is the mean of the fog regions' scales over every
// direction, for a bounce comes from everywhere, and in the open the whole sun (bake_light.hlsli, SunWithin); on the
// characters it goes by the artists' other scale (probes_common.hlsli, SunOnMoving).
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "view_layout.h"

namespace ff7rt {

struct SunScale {
  bool known = false;  // read from a View whose layout is view_layout.h's
  float marked = 1;    // the artists' dimmer, on the surfaces marked for it
  int regions = 0;
  float camera[3] = {};
  float region[4][4] = {};  // centre in the world and radius (cm)
  float light[4][4] = {};   // x: the sun's scale within

  // From three pieces of the View: the camera's row, the two scalars and the regions' eight rows.
  void Read(const float camera_row[4], float modifier, int count, const float rows[8][4]) {
    known = true;
    marked = modifier;
    regions = count;
    std::memcpy(camera, camera_row, sizeof(camera));
    std::memcpy(region, rows, sizeof(region));
    std::memcpy(light, rows + 4, sizeof(light));
  }

  // By the fog regions, for a surface seen from the camera along `direction` (sun_scale.hlsli's SunRegionScale).
  float Region(const float direction[3]) const {
    if (!known || regions < 1) return 1;
    if (regions == 1) return light[0][0];
    float whole = 0, sum = 0;
    for (int i = 0; i < std::min(regions, 4); ++i) {
      float along = 0, outside = -region[i][3] * region[i][3];
      for (int a = 0; a < 3; ++a) {
        const float c = region[i][a] - camera[a];
        along += c * direction[a];
        outside += c * c;
      }
      const float root = along * along - outside;
      if (outside >= 0 || root < 0) continue;
      const float half_way = std::sqrt(root), way = std::min(std::fabs(along - half_way), std::fabs(along + half_way));
      whole += way;
      sum += way * light[i][0];
    }
    return whole > 0 ? sum / whole : 1;
  }

  // Its mean over the directions of a cube's faces and corners, not under 0.
  float Mean() const {
    if (!known || regions < 1) return 1;
    if (regions == 1) return std::max(light[0][0], 0.0f);
    float sum = 0;
    int count = 0;
    for (int x = -1; x <= 1; ++x)
      for (int y = -1; y <= 1; ++y)
        for (int z = -1; z <= 1; ++z) {
          const int axes = std::abs(x) + std::abs(y) + std::abs(z);
          if (axes != 1 && axes != 3) continue;
          const float size = 1 / std::sqrt(static_cast<float>(axes));
          const float direction[3] = {static_cast<float>(x) * size, static_cast<float>(y) * size,
                                      static_cast<float>(z) * size};
          sum += Region(direction);
          ++count;
        }
    return std::max(sum / static_cast<float>(count), 0.0f);
  }
};

}  // namespace ff7rt
