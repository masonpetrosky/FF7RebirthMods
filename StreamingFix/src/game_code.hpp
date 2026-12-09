// What the Streaming Fix add-on finds in FINAL FANTASY VII REBIRTH's executable (Unreal Engine 4.26's D3D12 RHI), kept
// apart from ReShade so that a test can run it on the executable mapped as an image (tests/game_code_test.cpp):
// - d3d12.FastAllocator.MinPagesToRetain, an FAutoConsoleVariableRef: the int32 it names
//   (GD3D12FastAllocatorMinPagesToRetain), found from its registration (common/game_code.hpp);
// - the one place that reads it, FD3D12FastAllocatorPagePool::CleanupPages: mov eax, [rip+variable] and, two
//   register moves on, cmp [rcx+0x30], eax (the pool's page count against it). Found exactly once, it says the
//   variable is the engine's and still means what the add-on takes it to mean.
// SPDX-License-Identifier: MIT
#pragma once

#include <vector>

#include "common/game_code.hpp"

namespace streamingfix::game_code {

using namespace ff7r::game_code;

inline constexpr wchar_t kPagesName[] = L"d3d12.FastAllocator.MinPagesToRetain";
inline constexpr uint8_t kLoadEax[2] = {0x8B, 0x05};             // mov eax, [rip+disp32]
inline constexpr size_t kLoadEaxSize = 6;
inline constexpr uint8_t kComparePages[3] = {0x39, 0x41, 0x30};  // cmp [rcx+0x30], eax
inline constexpr size_t kCompareReach = 16;                      // at most this far after the load

// The loads of `variable` into eax that the page-count compare follows: the pool's trim.
inline std::vector<const uint8_t*> FindTrims(const Image& image, const void* variable) {
  std::vector<const uint8_t*> trims;
  const Section& text = image.text;
  const size_t tail = kLoadEaxSize + kCompareReach + sizeof(kComparePages);
  for (size_t i = 0; i + tail <= text.initialized; ++i) {
    const uint8_t* p = text.begin + i;
    if (p[0] != kLoadEax[0] || p[1] != kLoadEax[1] || RipTarget(p, kLoadEaxSize) != variable) continue;
    for (size_t gap = 0; gap <= kCompareReach; ++gap) {
      if (memcmp(p + kLoadEaxSize + gap, kComparePages, sizeof(kComparePages)) != 0) continue;
      trims.push_back(p);
      break;
    }
  }
  return trims;
}

// The engine's count of upload pages to keep: the variable of its registration when that lies in the game's data and
// exactly one trim reads it; null otherwise (another engine build: nothing is changed).
inline int32_t* FindPagesKept(const Image& image) {
  void* const variable = FindVariableRef(image, kPagesName);
  if (variable == nullptr || !image.data.Contains(variable, sizeof(int32_t)) ||
      (reinterpret_cast<uintptr_t>(variable) & 3) != 0)
    return nullptr;
  if (FindTrims(image, variable).size() != 1) return nullptr;
  return static_cast<int32_t*>(variable);
}

}  // namespace streamingfix::game_code
