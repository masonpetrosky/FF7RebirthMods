// The sky our rays find (docs/look.md, rule 2): as bright as a sky is under the sun that the game has there. Clouds
// veil the sun and leave the sky bright, so where the picture shows one brighter than that (shown_sky.hpp) it is that
// one. Where there is no sun, by night or in the rain, it is what the picture shows, and while that has not been seen
// yet there is none, and it is dark. Nothing here goes by the artists' own bake.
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

constexpr float kLowestSun = 0.08f;  // (at the horizon the air between tells nothing of a sun that is drawn as strong)

// A sky with some clouds under the whole of a sun at that height: no sky is brighter (nits).
inline float BrightestSky(const float to_sun[3]) {
  return (300.0f + 45000.0f * std::clamp(to_sun[2], kLowestSun, 1.0f)) / 3.14159265f;
}

// The sky's radiance (nits) under a sun of `lux` (square to its light) whose way there is `to_sun` (z up).
inline void SkyUnderSun(const float lux[3], const float to_sun[3], float rgb[3]) {
  // A clear sky's blue, 15,000 K, of luminance 1; what is not that is cloud in the sun's own light.
  constexpr float kClear[3] = {0.785f, 0.993f, 1.706f};
  const float s = std::clamp(to_sun[2], kLowestSun, 1.0f), sun = LuminanceOf(lux);
  if (!(sun > 0)) {
    rgb[0] = rgb[1] = rgb[2] = 0;
    return;
  }
  const float real = 133100.0f * std::exp(-0.21f / s);
  const float all = 300.0f + 45000.0f * s, clear = std::min((800.0f + 15500.0f * std::sqrt(s)) / all, 1.0f);
  const float nits = all * (sun / real) / 3.14159265f;
  for (int c = 0; c < 3; ++c) rgb[c] = nits * (clear * kClear[c] + (1 - clear) * lux[c] / sun);
}

// What the picture shows of the sky (shown_sky.hpp): its mean (nits), which look at it that is, at how many points, and
// what the same part of a clear sky is over that sky's mean (sky_shape.h).
struct ShownSky {
  float rgb[3] = {};
  uint64_t look = 0;  // of the looks that found any; 0: none has
  uint32_t points = 0;
  float clear = 1;
};

class Sky {
 public:
  enum class By : uint8_t { kNothing, kSun, kPicture, kClouds };

  // A frame: its sun, what of the whereabouts is new, the seconds since the last one, the picture's sky, and whether
  // that counts under a sun too.
  By Step(const float lux[3], const float to_sun[3], const Arrival& arrival, float seconds, const ShownSky& shown,
          float rgb[3], bool clouds = true) {
    // At another place, or another time of day, the last one's sky holds no more, nor does a look from before.
    const bool sun = LuminanceOf(lux) > 0;
    if (arrival.way != Arrival::Way::kOn || arrival.other_sun || sun != sun_) {
      seen_ = false;
      last_ = shown.look + kLate;
    }
    sun_ = sun;
    if (shown.look > last_ && shown.points > 0) {
      // In its stops: a flash of lightning moves it for its moment and no longer. What a window shows of it tells less.
      const float share = seen_ ? (1 - std::exp(-seconds / (sun ? kSunSeconds : kSeconds))) *
                                      std::min(static_cast<float>(shown.points) / kMany, 1.0f)
                                : 1;
      const auto follow = [share](float& kept, float now) {
        kept = std::exp2(std::lerp(std::log2(std::max(kept, 1e-6f)), std::log2(std::max(now, 1e-6f)), share));
      };
      for (int c = 0; c < 3; ++c) follow(shown_[c], shown.rgb[c]);
      follow(clear_, shown.clear);
      if (!seen_) stops_ = -kLowestStops;
      seen_ = true;
    }
    if (!sun) {
      for (int c = 0; c < 3; ++c) rgb[c] = seen_ ? shown_[c] : 0;
      return seen_ ? By::kPicture : By::kNothing;
    }
    SkyUnderSun(lux, to_sun, rgb);
    if (!seen_ || !clouds) return By::kSun;
    // Brighter than that part of a clear sky under this sun: clouds, as bright all round. Toward the sun a clear sky is
    // as bright as they are; so what tells is the most that any view of this place has shown.
    const float part = LuminanceOf(shown_), model = LuminanceOf(rgb);
    stops_ = std::max(stops_, std::log2(std::max(part, 1e-6f) / (clear_ * model)));
    const float cloud = std::clamp((stops_ - kClearStops) / (kCloudStops - kClearStops), 0.0f, 1.0f);
    const float veiled = std::min(part, BrightestSky(to_sun));
    if (!(cloud > 0 && veiled > model)) return By::kSun;
    const float mean = model * std::pow(veiled / model, cloud);
    for (int c = 0; c < 3; ++c) rgb[c] = mean * std::lerp(rgb[c] / model, shown_[c] / part, cloud);
    return By::kClouds;
  }

  // The part of the sky that the picture has shown here, and the mean of a clear sky with such a part (nits); 0 before
  // any was seen.
  struct Seen {
    float part = 0, clear = 0;
  };
  Seen seen() const {
    const float part = LuminanceOf(shown_);
    return seen_ ? Seen{part, part / clear_} : Seen{};
  }

 private:
  static constexpr uint64_t kLate = 8;  // looks that were on their way back from the GPU
  static constexpr float kSeconds = 2, kSunSeconds = 10;
  static constexpr float kMany = 26;  // points of a look's 2,560
  // The game's clear skies come to 1.7 times theirs at most in eight chapters, its clouded ones to 2.4 and more.
  static constexpr float kClearStops = 0.8f, kCloudStops = 1.25f, kLowestStops = 100;
  float shown_[3] = {}, clear_ = 1, stops_ = -kLowestStops;
  uint64_t last_ = 0;
  bool seen_ = false, sun_ = false;
};

}  // namespace ff7rt
