// What the Streaming Fix add-on finds in FINAL FANTASY VII REBIRTH's executable (Unreal Engine 4.26's D3D12 RHI), kept
// apart from ReShade so that a test can run it on the executable mapped as an image (tests/game_code_test.cpp):
// - d3d12.FastAllocator.MinPagesToRetain, an FAutoConsoleVariableRef: the int32 it names
//   (GD3D12FastAllocatorMinPagesToRetain), found from its registration (common/game_code.hpp);
// - the one place that reads it, FD3D12FastAllocatorPagePool::CleanupPages: mov eax, [rip+variable] and, two
//   register moves on, cmp [rcx+0x30], eax (the pool's page count against it). Found exactly once, it says the
//   variable is the engine's and still means what the add-on takes it to mean;
// - the residency manager's EnqueueSyncPoint, where it takes memory for one entry a GPU queue (kQueueRoom below).
// SPDX-License-Identifier: MIT
#pragma once

#include <vector>

#include "common/game_code.hpp"

namespace streamingfix::game_code {

using namespace ff7r::game_code;

inline constexpr wchar_t kPagesName[] = L"d3d12.FastAllocator.MinPagesToRetain";
inline constexpr uint8_t kLoadEax[2] = {0x8B, 0x05};  // mov eax, [rip+disp32]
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

// The crash at the start (docs/recon.md). EnqueueSyncPoint reads how many GPU queues there are, takes memory for that
// many entries and writes one for each queue in the list. A queue joins the list without the lock this runs under, so
// one that joins in between is written past the end. These are its instructions from the count to the size. The block
// is (count - 1 + room) times 16 bytes, two of them its own head: the game's room of 3 fits exactly the queues counted.
//   mov ebp, [rdi+0x78]; xor edx, edx; mov r15, [rdi+0xB0]; lea esi, [rbp-1]; add rsi, 3; shl rsi, 4; mov rcx, rsi
inline constexpr uint8_t kQueueRoom[] = {0x8B, 0x6F, 0x78, 0x33, 0xD2, 0x4C, 0x8B, 0xBF, 0xB0, 0x00, 0x00, 0x00, 0x8D,
                                         0x75, 0xFF, 0x48, 0x83, 0xC6, 0x03, 0x48, 0xC1, 0xE6, 0x04, 0x48, 0x8B, 0xCE};
inline constexpr size_t kQueueRoomByte = 18;
inline constexpr uint8_t kGameQueueRoom = 3;
inline constexpr uint8_t kSafeQueueRoom = kGameQueueRoom + 4;  // four more queues than were counted

// The byte that says how much room is taken, holding the game's value or ours; null unless exactly one place in the
// game's code reads like this.
inline uint8_t* FindQueueRoom(const Image& image) {
  uint8_t* found = nullptr;
  const Section& text = image.text;
  for (size_t i = 0; i + sizeof(kQueueRoom) <= text.initialized; ++i) {
    uint8_t* const p = text.begin + i;
    if (p[0] != kQueueRoom[0] || memcmp(p, kQueueRoom, kQueueRoomByte) != 0 ||
        memcmp(p + kQueueRoomByte + 1, kQueueRoom + kQueueRoomByte + 1, sizeof(kQueueRoom) - kQueueRoomByte - 1) != 0)
      continue;
    if (found != nullptr) return nullptr;
    found = p + kQueueRoomByte;
  }
  return found != nullptr && (*found == kGameQueueRoom || *found == kSafeQueueRoom) ? found : nullptr;
}

}  // namespace streamingfix::game_code
