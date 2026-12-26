// SPDX-License-Identifier: MIT
// SR and Ray Reconstruction use separate model families. A driver override can supersede either hint.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "common/adapter.hpp"

namespace dlss_models {

// SR's setting: 0, the default, leaves the game's own hints, kAuto asks for NVIDIA's newest model for the GPU and mode.
// (To the SDK a hint of 0 means NVIDIA's default.)
constexpr int kAuto = -1;
constexpr int kSdk = 0;
constexpr int kK = 11;

constexpr int SrSetting(int requested) {
  switch (requested) {
    case kSdk:
    case 5:  // Existing, deprecated CNN choice. Never select it automatically.
    case 10:
    case kK:
    case 12:
    case 13:
    case kAuto:
      return requested;
    default:
      return kSdk;
  }
}

constexpr int RrSetting(int requested) {
  return requested >= 4 && requested <= 6 ? requested : kSdk;
}

constexpr int SrHint(int requested, bool pre_ada) {
  const int choice = SrSetting(requested);
  return choice == kAuto ? (pre_ada ? kK : kSdk) : choice;
}

constexpr const char* kSrNames[] = {
    "The game's own (E)", "Newest for the GPU and mode", "E (DLSS 3)", "J", "K (DLSS 4)", "L (DLSS 4.5)",
    "M (DLSS 4.5)"};
constexpr int kSrChoices[] = {kSdk, kAuto, 5, 10, kK, 12, 13};
constexpr int kSrCount = sizeof(kSrChoices) / sizeof(kSrChoices[0]);
static_assert(kSrCount == sizeof(kSrNames) / sizeof(kSrNames[0]));
constexpr const char* kRrNames[] = {"NVIDIA default", "D", "E", "F"};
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
    "The game asks for E, the model of DLSS 3. The newer ones are sharper and steadier in motion, and slower: at 4K\n"
    "Performance on an RTX 5070 Ti, K takes 0.9 ms a frame more and M 1.5 ms (161 fps become 142 and 131).\n"
    "Newest: K on RTX 20 and 30; elsewhere K at native, Quality and Balanced, M at Performance, L at Ultra "
    "Performance.\n"
    "The NVIDIA app can override these requests.";
inline constexpr const char* kRrHelp =
    "Ray Reconstruction replaces Super Resolution and has separate presets.\n"
    "DLSS 310.9.16 defaults to F. D and E are older alternatives. E prioritizes depth of field.\n"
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
