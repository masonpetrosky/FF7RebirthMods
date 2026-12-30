// SPDX-License-Identifier: MIT
#pragma once

#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cwchar>
#include <cwctype>

namespace ff7r {
template <std::size_t N>
float ParseIniFloat(const wchar_t (&text)[N], std::size_t length, float fallback) {
  // GetPrivateProfileStringW returns N-1 for both truncation and an exact fit.
  if (!length || length >= N - 1 || text[length] != 0) return fallback;
  wchar_t* end = nullptr;
  errno = 0;
  const float value = std::wcstof(text, &end);
  if (end == text || errno == ERANGE || !std::isfinite(value)) return fallback;
  while (std::iswspace(*end)) ++end;
  return end == text + length ? value : fallback;
}
}  // namespace ff7r
