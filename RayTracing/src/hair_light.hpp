// Where the light passes' rays start and what hair lets past, a word of their constants (hair_light.hlsli reads it).
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>

namespace ff7rt {

// How far toward the light a hair pixel's shadow ray starts, in cm, and the most it can (a byte of 1/20 cm).
inline constexpr float kHairStart = 0.3f, kHairMost = 12.75f;
inline constexpr float kHairLets = 0.6f;  // the share of the light one card of hair lets past

inline uint32_t HairLetsByte(float lets) {
  return static_cast<uint32_t>(std::clamp(lets, 0.0f, 1.0f) * 255.0f + 0.5f) << 16;
}
inline uint32_t HairWord(float start, float lets) {
  return static_cast<uint32_t>(std::clamp(start, 0.0f, kHairMost) * 20.0f + 0.5f) | HairLetsByte(lets);
}

}  // namespace ff7rt
