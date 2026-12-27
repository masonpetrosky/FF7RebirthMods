// SPDX-License-Identifier: MIT
// SR and Ray Reconstruction use separate model families. A driver override can supersede either hint.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/adapter.hpp"
#include "library_version.hpp"

namespace dlss_models {

// SR's setting: kAuto, the default, asks for the model NVIDIA recommends for the GPU and mode (K, L or M), 0 leaves the
// game's own hints (E, which NVIDIA has deprecated). To the SDK a hint of 0 means its own default for the mode.
constexpr int kAuto = -1;
constexpr int kSdk = 0;
constexpr int kK = 11, kL = 12, kM = 13;

constexpr int SrSetting(int requested) {
  switch (requested) {
    case 5:  // Existing, deprecated CNN choice. Never select it automatically.
    case 10:
    case kK:
    case kL:
    case kM:
    case kSdk:
      return requested;
    default:
      return kAuto;
  }
}

constexpr int RrSetting(int requested) {
  return requested >= 4 && requested <= 6 ? requested : kSdk;
}

// The first libraries with K, and with L and M, whose own defaults are the modes' recommended models since. The game
// ships 310.3.
constexpr uint64_t kFirstWithK = npcmotion::PackVersion(310, 2, 0, 0),
                   kFirstWithLM = npcmotion::PackVersion(310, 5, 0, 0);

// The hint for a library of `version` (0: not known, taken for a new one).
constexpr int SrHint(int requested, bool pre_ada, uint64_t version) {
  const int choice = SrSetting(requested);
  const bool old = version != 0 && version < kFirstWithLM;
  if (choice == kAuto ? !pre_ada && !old : choice < kK) return choice == kAuto ? kSdk : choice;
  const int model = choice == kAuto || (old && choice > kK) ? kK : choice;
  return version != 0 && version < kFirstWithK ? kSdk : model;
}

constexpr const char* kSrNames[] = {"Auto (recommended)", "K (DLSS 4)",          "L (DLSS 4.5)",  "M (DLSS 4.5)",
                                    "J (older)",          "E (DLSS 3, fastest)", "Game's own (E)"};
constexpr int kSrChoices[] = {kAuto, kK, kL, kM, 10, 5, kSdk};
constexpr int kSrCount = sizeof(kSrChoices) / sizeof(kSrChoices[0]);
static_assert(kSrCount == sizeof(kSrNames) / sizeof(kSrNames[0]));
constexpr const char* kRrNames[] = {"Auto (recommended)", "D", "E", "F"};
constexpr int kRrChoices[] = {kSdk, 4, 5, 6};
constexpr int kRrCount = sizeof(kRrChoices) / sizeof(kRrChoices[0]);
static_assert(kRrCount == sizeof(kRrNames) / sizeof(kRrNames[0]));

constexpr int SrIndex(int setting) {
  for (int i = 0; i < kSrCount; ++i)
    if (kSrChoices[i] == setting) return i;
  return 0;
}

constexpr int RrIndex(int setting) {
  for (int i = 0; i < kRrCount; ++i)
    if (kRrChoices[i] == setting) return i;
  return 0;
}

inline constexpr const char* kSrHelp =
    "Applies while Ray Reconstruction is off. Auto asks for the model NVIDIA recommends: K at Quality, Balanced\n"
    "and DLAA, M at Performance, L at Ultra Performance. RTX 20 and 30, and DLSS files older than 310.5 (the\n"
    "game's own), get K in every mode. NVIDIA has deprecated E, the model the game asks for.\n"
    "At 4K Performance on an RTX 5070 Ti we measured 161 fps with E, 142 with K and 131 with M.\n"
    "The NVIDIA app can override these requests.";
inline constexpr const char* kRrHelp =
    "Ray Reconstruction replaces Super Resolution. Leave this on Auto for our lighting.\n"
    "We recommend DLSS 310.9.16. Auto requests F on 310.9 or newer and D on the game's original 310.3.\n"
    "The NVIDIA app can override these requests.";

// Only positively identified Turing / Ampere RTX families get the SR performance preference.
// In particular "RTX 2000 Ada" and "RTX PRO 2000 Blackwell" are not GeForce RTX 20 cards.
inline bool PreferK(uint32_t vendor, std::wstring_view description) {
  if (vendor != 0x10de) return false;
  std::wstring s(description);
  for (wchar_t& c : s)
    if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
  if (s.find(L"ada") != s.npos || s.find(L"blackwell") != s.npos || s.find(L"rtx pro") != s.npos) return false;
  if (s.find(L"titan rtx") != s.npos || s.find(L"quadro rtx ") != s.npos) return true;
  const size_t at = s.find(L"rtx ");
  if (at == s.npos) return false;
  const std::wstring_view model = std::wstring_view(s).substr(at + 4);
  const bool workstation = model.starts_with(L"a");
  const auto digits = model.substr(workstation ? 1 : 0);
  size_t n = 0;
  while (n < digits.size() && digits[n] >= L'0' && digits[n] <= L'9') ++n;
  if (workstation) return n == 3 || n == 4;
  return n == 4 && (digits.starts_with(L"20") || digits.starts_with(L"30"));
}

// Match the adapter used by the game's command list, even on hybrid laptops. Do not change a
// driver profile or assume that the primary display or the first device is the rendering GPU.
inline bool PreferK(ID3D12Device* device) {
  const Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter = ff7r::AdapterOf(device);
  DXGI_ADAPTER_DESC1 desc{};
  return adapter != nullptr && SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 &&
         PreferK(desc.VendorId, desc.Description);
}

}  // namespace dlss_models
