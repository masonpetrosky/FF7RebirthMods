// SPDX-License-Identifier: MIT
#include "common/ini_float.hpp"

#include <cstdio>
#include <initializer_list>

int main() {
  for (const auto* input : {L"", L"  ", L"-1oops", L"1.2.3", L"nan", L"inf", L"1e90", L"-1e-90", L"1 ; note"}) {
    wchar_t text[32]{};
    std::swprintf(text, 32, L"%ls", input);
    if (ff7r::ParseIniFloat(text, std::wcslen(text), 7) != 7) return 1;
  }
  wchar_t valid[32] = L" \t-1.25e0  ";
  if (ff7r::ParseIniFloat(valid, std::wcslen(valid), 7) != -1.25f) return 2;
  constexpr wchar_t truncated[] = L"-1.5";
  if (ff7r::ParseIniFloat(truncated, 4, 7) != 7) return 3;
  std::puts("INI float checks passed");
}
