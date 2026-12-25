// Where and when the view is, frame by frame, for what our light remembers of a place: the sky's level, the probes and
// the bounce cache (addon_passes_gi.cpp).
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ff7rt {

// What a frame has come to since the one before.
struct Arrival {
  enum class Way : uint8_t {
    kOn,    // the same place, or a few steps on
    kCut,   // far off, from one frame to the next (a flashback's stage)
    kLoad,  // another place after a pause: nothing that is known holds there
  };
  Way way = Way::kOn;
  float metres = 0;        // from where the last frame's camera stood
  bool arriving = false;   // it came by a load or a cut a moment ago
  bool other_sun = false;  // another time of day where it was already: a sun far brighter or darker, one more, one gone
};

class Whereabouts {
 public:
  static constexpr uint32_t kArriving = 120;  // frames

  // A frame of ours: its camera (cm, the world's), the seconds since the last one, and its sun (lux; 0: the view draws
  // none).
  Arrival Step(const float camera[3], double seconds, float lux) {
    constexpr double kPause = 1;               // s
    constexpr float kFar = 20, kFarOff = 500;  // m: after a pause, and from one frame to the next
    constexpr float kOtherSun = 4;             // times (gi.hlsl's)
    Arrival a;
    float way = 0;
    for (int i = 0; i < 3; ++i) {
      const float d = camera[i] - stood_[i];
      way += d * d;
      stood_[i] = camera[i];
    }
    const float before = lux_;
    lux_ = lux;
    if (before < 0) return a;  // (the first)
    a.metres = std::sqrt(way) / 100;
    if (seconds > kPause && a.metres > kFar) a.way = Arrival::Way::kLoad;
    else if (a.metres > kFarOff) a.way = Arrival::Way::kCut;
    since_ = a.way != Arrival::Way::kOn ? 0 : std::min(since_ + 1, kArriving);
    a.arriving = since_ < kArriving;
    a.other_sun = a.way == Arrival::Way::kOn && std::max(lux, before) > kOtherSun * std::min(lux, before);
    return a;
  }

 private:
  float stood_[3] = {};
  float lux_ = -1;
  uint32_t since_ = kArriving;
};

}  // namespace ff7rt
