// ReShade announces an indirect draw just before calling ExecuteIndirect. Another add-on can cancel the draw.
// Keep the identity of that one call, never a pointer to the list's private data.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <utility>

namespace ff7rt::addon {

template <typename List>
struct WaterIndirect {
  List* list = nullptr;
  uint64_t native = 0, arguments = 0, offset = 0;
  uint32_t count = 0;
  uint64_t generation = 0;

  void Cancel() { list = nullptr; }
  void Cancel(List* closing) {
    if (list == closing) Cancel();
  }

  List* Take(uint64_t self, uint64_t buffer, uint64_t at, uint32_t draws, uint64_t current) {
    List* const pending = std::exchange(list, nullptr);
    if (self != native || buffer != arguments || at != offset || draws != count || current != generation)
      return nullptr;
    return pending;
  }
};

}  // namespace ff7rt::addon
