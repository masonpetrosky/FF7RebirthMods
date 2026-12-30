// The words that our passes share, as the tests make them up (src/atmosphere/sky_level.hlsli, and what lies behind
// them). SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "atmosphere/mist.h"
#include "gpu.hpp"

namespace ff7rt::test {

// `words` at its start and zeros to its end. The shaders read it by its address alone, with nothing to stop them at a
// shorter one's end: they took the mist's word from the memory behind it (2026-12-27: a hung device).
template <typename T>
ID3D12Resource* UploadSky(const Gpu& gpu, const std::vector<T>& words) {
  std::vector<uint8_t> bytes(mist::kMistEnd, 0);
  memcpy(bytes.data(), words.data(), std::min(words.size() * sizeof(T), bytes.size()));
  return gpu.Upload(bytes);
}

// A sky of `nits` all over, that leans nowhere, and half of it from below the horizon (sky.hpp, SkySpread).
inline std::vector<float> SkyWords(float nits) {
  return {nits, nits, nits, 1, 0, 0, 0.5f};
}

}  // namespace ff7rt::test
