// The sky our rays find (docs/look.md, rule 2): as bright as a sky is under the sun that the game has there. Clouds
// veil the sun and leave the sky bright, so where the picture shows one brighter than that (shown_sky.hpp) it is that
// one, the mean of all its parts that were seen from there. Where there is no sun, by night or in the rain, it is what
// the picture has shown, and while that has not been seen yet there is none, and it is dark. Nothing here goes by the
// artists' own bake.
//
// How bright a sky is follows from how high the sun stands. On level ground its light in lux, s being the sine of the
// sun's height:
//   the sun, square to its light, through the air        133,100 exp(-0.21 / s)
//   a clear sky                                          800 + 15,500 sqrt(s)
//   a part-clouded one, the sun behind clouds at times   300 + 45,000 s
// (Illuminating Engineering Society, "Recommended practice for the calculation of daylight availability", 1984.) The
// game's sun is weaker or stronger than that by the scene, and its sky by as much. Beside a whole sun belongs the clear
// one: with it the light in the open shade is a fifth of that in the sun, with the part-clouded one a third. The clear
// skies that the game draws, each point by what a clear sky has there (sky_shape.h), have 1.1 to 1.5 times its light in
// eight chapters: a few white clouds stand in them (docs/recon.md, "Daylight against a real sky").
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "atmosphere/sky_shape.h"
#include "atmosphere/whereabouts.hpp"

namespace ff7rt {

inline float LuminanceOf(const float c[3]) {
  return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

constexpr float kLowestSun = 0.08f;  // (at the horizon the air between tells nothing of a sun that is drawn as strong)

// Whether the sky has its light from that sun. A stage light from below the ground (Chapter 14's opening) is none: 6
// degrees below the horizon ends the twilight that one can read by.
inline bool SunInSky(const float lux[3], const float to_sun[3]) {
  return LuminanceOf(lux) > 0 && to_sun[2] > -0.1f;
}

constexpr float kFewClouds = 1.3f;  // a clear sky with the few clouds of the game's, over one with none

// A part-clouded sky under the whole of a sun at that height: no sky is brighter (nits).
inline float BrightestSky(const float to_sun[3]) {
  const float s = std::clamp(to_sun[2], kLowestSun, 1.0f);
  return std::max(300.0f + 45000.0f * s, kFewClouds * (800.0f + 15500.0f * std::sqrt(s))) / 3.14159265f;
}

// How strong the game's sun is beside a real one at that height.
inline float OfARealSun(const float lux[3], const float to_sun[3]) {
  return LuminanceOf(lux) / (133100.0f * std::exp(-0.21f / std::clamp(to_sun[2], kLowestSun, 1.0f)));
}

// The sky's radiance (nits) under a sun of `lux` (square to its light) whose way there is `to_sun` (z up).
inline void SkyUnderSun(const float lux[3], const float to_sun[3], float rgb[3]) {
  // A clear sky's blue, 15,000 K, of luminance 1; what is not that is cloud in the sun's own light.
  constexpr float kClear[3] = {0.785f, 0.993f, 1.706f};
  const float s = std::clamp(to_sun[2], kLowestSun, 1.0f), sun = LuminanceOf(lux);
  if (!SunInSky(lux, to_sun)) {
    rgb[0] = rgb[1] = rgb[2] = 0;
    return;
  }
  const float clear = (800.0f + 15500.0f * std::sqrt(s)) * OfARealSun(lux, to_sun) / 3.14159265f;
  for (int c = 0; c < 3; ++c) rgb[c] = clear * (kClear[c] + (kFewClouds - 1) * lux[c] / sun);
}

// How a sky's light lies over it, in its mean. It leans toward the sun: along the way `d` it is 1 + d.xy . lean, which
// leaves the light on level ground as it is and gives a wall that faces away from the sun what a clear sky does
// (sky_shape.h). That sky's own shape does so too, but it is four to nine times its mean by the sun, and rays that find
// that patch or miss it made the light two fifths noisier (docs/recon.md, "Daylight against a real sky"). A way that
// ends below the horizon sees `ground` of the mean: open country that sends back a fifth of the light on it, which is
// the sky's and, in the sun, the sun's.
struct SkySpread {
  float lean[2] = {}, ground = 0.5f;
};

// Of a sky of luminance `nits`; `cloud`: how much of it is clouds that lie before the sun (0 to 1); `behind`:
// ClearSkyBehind() of that sun's height.
inline SkySpread SpreadOf(const float lux[3], const float to_sun[3], float nits, float cloud, float behind) {
  constexpr float kGround = 0.2f, kWall = 2.0f / 3;  // (the mean way that a wall's light comes by, along its normal)
  SkySpread spread;
  const float sun = SunInSky(lux, to_sun) ? LuminanceOf(lux) : 0, clear = sun > 0 ? (1 - cloud) / kFewClouds : 0;
  // (A sun near the zenith is on no side.)
  const float flat = std::max(std::hypot(to_sun[0], to_sun[1]), 0.5f),
              lean = clear * std::max(1 - behind, 0.0f) / kWall;
  for (int i = 0; i < 2; ++i) spread.lean[i] = lean * to_sun[i] / flat;
  spread.ground = nits > 0 ? kGround * (1 + sun * std::max(to_sun[2], 0.0f) / (3.14159265f * nits)) : 0;
  return spread;
}

// What the picture shows of the sky (shown_sky.hpp): its mean (nits), which look at it that is, at how many points, and
// what the same part of a clear sky is over that sky's mean (sky_shape.h); and by the parts of the sky, in stops of a
// nit.
struct ShownSky {
  float rgb[3] = {};
  uint64_t look = 0;  // of the looks that found any; 0: none has
  uint32_t points = 0;
  float clear = 1;
  struct Part {
    float stops[3] = {};
    uint32_t points = 0;
  } parts[kSkyParts];
};

class Sky {
 public:
  enum class By : uint8_t { kNothing, kSun, kPicture, kClouds };

  // A frame: its sun, what of the whereabouts is new, the seconds since the last one, the picture's sky, and whether
  // that counts under a sun too.
  By Step(const float lux[3], const float to_sun[3], const Arrival& arrival, float seconds, const ShownSky& shown,
          float rgb[3], bool clouds = true) {
    // At another place, or another time of day, the last one's sky holds no more, nor does a look from before.
    const bool sun = SunInSky(lux, to_sun);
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
      Keep(shown, seconds);
      if (!seen_) stops_ = -kLowestStops;
      seen_ = true;
    }
    if (std::fabs(to_sun[2] - height_) > 1e-3f) {  // (its sum takes some 20 us)
      height_ = to_sun[2];
      behind_ = ClearSkyBehind(height_);
    }
    float cloud = 0;
    const By by = Find(lux, to_sun, clouds, rgb, &cloud);
    spread_ = SpreadOf(lux, to_sun, LuminanceOf(rgb), cloud, behind_);
    return by;
  }

  // How the last frame's lies.
  const SkySpread& spread() const { return spread_; }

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
  // The sky of a place is the mean of all its parts that were seen there, so a turn of the camera changes no light: it
  // was the mean of what one looks at, and in Chapter 5 that moved by a third in half a minute. A part that comes into
  // view counts little at first, so that the light grows into what the turn has shown.
  void Keep(const ShownSky& shown, float seconds) {
    if (!seen_)
      for (Part& part : parts_) part = {};
    const float follows = 1 - std::exp(-seconds / (sun_ ? kCloudSeconds : kSeconds)),
                grows = seen_ ? 1 - std::exp(-seconds / kSunSeconds) : 1;
    double sums[3] = {}, whole = 0;
    for (int i = 0; i < kSkyParts; ++i) {
      Part& part = parts_[i];
      const ShownSky::Part& now = shown.parts[i];
      if (now.points > 0) {
        const float told = std::min(static_cast<float>(now.points) / kMany, 1.0f);
        const float share = part.weight > 0 ? follows * told : 1;
        for (int c = 0; c < 3; ++c) part.stops[c] += (now.stops[c] - part.stops[c]) * share;
        part.weight += std::max(told - part.weight, 0.0f) * grows;
      }
      const double weight = double{part.weight} * SkyPartSize(i);
      for (int c = 0; c < 3; ++c) sums[c] += weight * part.stops[c];
      whole += weight;
    }
    for (int c = 0; c < 3 && whole > 0; ++c) here_[c] = static_cast<float>(std::exp2(sums[c] / whole));
  }

  By Find(const float lux[3], const float to_sun[3], bool clouds, float rgb[3], float* cloud) {
    if (!sun_) {
      for (int c = 0; c < 3; ++c) rgb[c] = seen_ ? here_[c] : 0;
      return seen_ ? By::kPicture : By::kNothing;
    }
    SkyUnderSun(lux, to_sun, rgb);
    if (!seen_ || !clouds) return By::kSun;
    // Brighter than that part of a part-clouded sky under this sun: clouds before it, as bright all round. Toward the
    // sun a clear sky is as bright as they are; so what tells is the most that any view of this place has shown.
    const float part = std::max(LuminanceOf(here_), 1e-6f), model = LuminanceOf(rgb);
    const float most = BrightestSky(to_sun) * OfARealSun(lux, to_sun);
    stops_ = std::max(stops_, std::log2(std::max(LuminanceOf(shown_), 1e-6f) / (clear_ * most)));
    const float share = std::clamp((stops_ - kClearStops) / (kCloudStops - kClearStops), 0.0f, 1.0f);
    const float veiled = std::min(part, BrightestSky(to_sun));
    if (!(share > 0 && veiled > model)) return By::kSun;
    *cloud = share;
    const float mean = model * std::pow(veiled / model, share);
    for (int c = 0; c < 3; ++c) rgb[c] = mean * std::lerp(rgb[c] / model, here_[c] / part, share);
    return By::kClouds;
  }

  static constexpr uint64_t kLate = 8;  // looks that were on their way back from the GPU
  static constexpr float kSeconds = 2, kSunSeconds = 10;
  static constexpr float kCloudSeconds = 30;  // a part seen again under a sun: another corner of it, not a change
  static constexpr float kMany = 26;          // points of a look's 2,560
  // The game's clear skies come to 1.7 times that at most in eight chapters, its clouded ones to 2.4 and more.
  static constexpr float kClearStops = 0.8f, kCloudStops = 1.25f, kLowestStops = 100;
  struct Part {
    float stops[3] = {}, weight = 0;
  } parts_[kSkyParts];
  float here_[3] = {};                                       // the mean of those
  float shown_[3] = {}, clear_ = 1, stops_ = -kLowestStops;  // what one looks at
  uint64_t last_ = 0;
  bool seen_ = false, sun_ = false;
  float height_ = -2, behind_ = 1;
  SkySpread spread_;
};

}  // namespace ff7rt
