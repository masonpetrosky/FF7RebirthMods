// The sky our rays find (docs/look.md, rule 2): as bright as a sky is under the sun that the game has there. Where it
// has none, by night or in the rain, as bright as the sky that the picture shows (shown_sky.hpp); while that has not
// been seen yet there is none, and it is dark. Nothing here goes by the artists' own bake.
//
// How bright a sky is follows from how high the sun stands. On level ground its light in lux, s being the sine of the
// sun's height:
//   the sun, square to its light, through the air        133,100 exp(-0.21 / s)
//   a clear sky                                          800 + 15,500 sqrt(s)
//   a sky with some clouds, as these mostly are          300 + 45,000 s
// (Illuminating Engineering Society, "Recommended practice for the calculation of daylight availability", 1984.) The
// game's sun is weaker or stronger than that by the scene, and its sky by as much. Against the skies the game draws in
// eleven chapters that comes out within a factor of 1.5 in the mean. SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "whereabouts.hpp"

namespace ff7rt {

inline float LuminanceOf(const float c[3]) {
  return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

// The sky's radiance (nits) under a sun of `lux` (square to its light) whose way there is `to_sun` (z up).
inline void SkyUnderSun(const float lux[3], const float to_sun[3], float rgb[3]) {
  constexpr float kLowest = 0.08f;  // (at the horizon the air between tells nothing of a sun that is drawn as strong)
  // A clear sky's blue, 15,000 K, of luminance 1; what is not that is cloud in the sun's own light.
  constexpr float kClear[3] = {0.785f, 0.993f, 1.706f};
  const float s = std::clamp(to_sun[2], kLowest, 1.0f), sun = LuminanceOf(lux);
  if (!(sun > 0)) {
    rgb[0] = rgb[1] = rgb[2] = 0;
    return;
  }
  const float real = 133100.0f * std::exp(-0.21f / s);
  const float all = 300.0f + 45000.0f * s, clear = std::min((800.0f + 15500.0f * std::sqrt(s)) / all, 1.0f);
  const float nits = all * (sun / real) / 3.14159265f;
  for (int c = 0; c < 3; ++c) rgb[c] = nits * (clear * kClear[c] + (1 - clear) * lux[c] / sun);
}

// What the picture shows of the sky (shown_sky.hpp): its mean (nits), and which look at it that is.
struct ShownSky {
  float rgb[3] = {};
  uint64_t look = 0;  // of the looks that found any; 0: none has
};

class Sky {
 public:
  enum class By : uint8_t { kNothing, kSun, kPicture };

  // A frame: its sun, what of the whereabouts is new, the seconds since the last one, the picture's sky.
  By Step(const float lux[3], const float to_sun[3], const Arrival& arrival, float seconds, const ShownSky& shown,
          float rgb[3]) {
    // At another place, or another time of day, the last one's sky holds no more, nor does a look from before.
    if (arrival.way != Arrival::Way::kOn || arrival.other_sun) {
      by_ = By::kNothing;
      last_ = shown.look + kLate;
    }
    if (LuminanceOf(lux) > 0) {
      SkyUnderSun(lux, to_sun, rgb_);
      by_ = By::kSun;
      last_ = shown.look + kLate;
    } else {
      if (by_ == By::kSun) by_ = By::kNothing;
      if (shown.look > last_) {
        // (In its stops: a flash of lightning moves it for its moment and no longer.)
        const float share = by_ == By::kPicture ? 1 - std::exp(-seconds / kSeconds) : 1;
        for (int c = 0; c < 3; ++c)
          rgb_[c] = std::exp2(
              std::lerp(std::log2(std::max(rgb_[c], 1e-6f)), std::log2(std::max(shown.rgb[c], 1e-6f)), share));
        by_ = By::kPicture;
      }
    }
    if (by_ == By::kNothing) std::fill(rgb_, rgb_ + 3, 0.0f);
    std::memcpy(rgb, rgb_, sizeof(rgb_));
    return by_;
  }

 private:
  static constexpr uint64_t kLate = 8;  // looks that were on their way back from the GPU
  static constexpr float kSeconds = 2;
  float rgb_[3] = {};
  uint64_t last_ = 0;
  By by_ = By::kNothing;
};

}  // namespace ff7rt
