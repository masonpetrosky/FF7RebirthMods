// How a clear sky's light is spread over it, for what a part of one tells of the whole (sky.hpp; shown_sky.hlsl): the
// International Commission on Illumination's standard general sky (CIE S 011), its clear one. C++ and HLSL alike.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SKY_SHAPE_H
#define FF7RT_SKY_SHAPE_H

#ifdef __cplusplus
#include <algorithm>
#include <cmath>

namespace ff7rt {
#define FF7RT_SKY_FN inline
using std::acos;
using std::clamp;
using std::exp;
using std::max;
constexpr int kSkyParts = 24;
#else
#define FF7RT_SKY_FN
static const int kSkyParts = 24;
#endif

// The part of the sky that a way lies in: eight round the horizon by three upward, up to 14 degrees, to 37 and above.
FF7RT_SKY_FN int SkyPartOf(float x, float y, float z) {
  const int up = z < 0.25f ? 0 : z < 0.6f ? 8 : 16;
  const bool steep = (y < 0 ? -y : y) > (x < 0 ? -x : x);
  return up + (x < 0 ? 4 : 0) + (y < 0 ? 2 : 0) + (steep ? 1 : 0);
}

// How much of the sky such a part is.
FF7RT_SKY_FN float SkyPartSize(int part) {
  return (part < 8 ? 0.25f : part < 16 ? 0.35f : 0.4f) / 8;
}

// Bright round the sun and by the horizon, at its darkest a quarter of a circle from the sun. By the cosines of a way's
// angle from straight up and from the sun, in a unit of its own (ClearSkyMean).
FF7RT_SKY_FN float ClearSkyAt(float up, float by_sun) {
  const float away = acos(clamp(by_sun, -1.0f, 1.0f));
  return (1.0f + 10.0f * (exp(-3.0f * away) - 0.00898f) + 0.45f * by_sun * by_sun) *
         (1.0f - exp(-0.32f / max(up, 0.02f)));
}

#ifdef __cplusplus
#undef FF7RT_SKY_FN

// Its mean, by the light it sends on level ground, under a sun whose way has that height.
inline float ClearSkyMean(float sun_up) {
  constexpr int kRings = 32, kParts = 32;
  constexpr float kPi = 3.14159265f;
  const float su = std::clamp(sun_up, 0.0f, 1.0f), flat = std::sqrt(1 - su * su);
  float sum = 0;
  for (int i = 0; i < kRings; ++i) {
    const float up = std::sqrt((static_cast<float>(i) + 0.5f) / kRings);  // (each ring sends the ground as much)
    const float out = std::sqrt(1 - up * up);
    for (int j = 0; j < kParts; ++j)
      sum += ClearSkyAt(up, up * su + out * flat * std::cos((static_cast<float>(j) + 0.5f) * kPi / kParts));
  }
  return sum / (kRings * kParts);
}

// What it sends on a wall that faces away from the sun, over what an even sky as bright on level ground sends there.
inline float ClearSkyBehind(float sun_up) {
  constexpr int kRings = 32, kParts = 32;
  constexpr float kPi = 3.14159265f;
  const float su = std::clamp(sun_up, 0.0f, 1.0f), flat = std::sqrt(1 - su * su);
  float sum = 0, even = 0;
  for (int i = 0; i < kRings; ++i) {
    const float up = (static_cast<float>(i) + 0.5f) / kRings, out = std::sqrt(1 - up * up);
    for (int j = 0; j < kParts; ++j) {
      const float along = -out * std::cos((static_cast<float>(j) + 0.5f) * 0.5f * kPi / kParts);
      sum += ClearSkyAt(up, up * su + along * flat) * -along;
      even -= along;
    }
  }
  return sum / (even * ClearSkyMean(sun_up));
}

}  // namespace ff7rt
#endif

#endif  // FF7RT_SKY_SHAPE_H
