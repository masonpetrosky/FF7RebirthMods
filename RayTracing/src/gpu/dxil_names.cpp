// SPDX-License-Identifier: MIT

#include "gpu/dxil_names.hpp"

#include <cstring>

namespace ff7rt {

bool ContainsBytes(const void* code, size_t size, std::string_view text) {
  const auto* bytes = static_cast<const char*>(code);
  for (size_t i = 0; i + text.size() <= size; ++i)
    if (bytes[i] == text[0] && memcmp(bytes + i, text.data(), text.size()) == 0) return true;
  return false;
}

}  // namespace ff7rt
