// Offline tests for SR model hints by adapter and independent RR choices by runtime.
// SPDX-License-Identifier: MIT

#include "rr_preset.hpp"

#include <cstdio>
#include <map>
#include <string>

#include "dlss_models.hpp"
#include "sr_hints.hpp"

int main() {
  using namespace npcmotion::rr;
  int wrong = 0;
  constexpr uint64_t kNew = PackVersion(310, 9, 16, 0), kGames = PackVersion(310, 3, 0, 0);
  const auto expect = [&](const char* name, bool older) {
    const std::string text(name);
    const bool use_k = dlss_models::PreferK(0x10de, std::wstring(text.begin(), text.end()));
    const bool ok = use_k == older && dlss_models::SrHint(-1, use_k, kNew) == (older ? 11 : 0);
    if (!ok) ++wrong;
    std::printf("  %s %-44s -> SR %s\n", ok ? "ok  " : "FAIL", name, use_k ? "K" : "SDK");
  };
  expect("NVIDIA GeForce RTX 5070 Ti", false);
  expect("NVIDIA GeForce RTX 5090", false);
  expect("NVIDIA GeForce RTX 4090", false);
  expect("NVIDIA GeForce RTX 4060 Laptop GPU", false);
  expect("NVIDIA RTX 2000 Ada Generation", false);
  expect("NVIDIA RTX 6000 Ada Generation", false);
  expect("NVIDIA RTX PRO 6000 Blackwell Workstation Edition", false);
  expect("NVIDIA GeForce RTX 3090", true);
  expect("NVIDIA GeForce RTX 3060 Laptop GPU", true);
  expect("NVIDIA GeForce RTX 2080 Ti", true);
  expect("NVIDIA GeForce RTX 2060 SUPER", true);
  expect("NVIDIA RTX A4000", true);
  expect("NVIDIA RTX A2000 12GB", true);
  expect("Quadro RTX 6000", true);
  expect("NVIDIA TITAN RTX", true);
  expect("Some future card", false);
  if (RequestedPreset(kPresetAuto) != kPresetF || RequestedPreset(kPresetE) != kPresetE ||
      RequestedPreset(kPresetD) != kPresetD || RequestedPreset(kPresetF) != kPresetF)
    ++wrong;
  for (const int setting : dlss_models::kSrChoices) {
    if (setting != dlss_models::kAuto &&
        (dlss_models::SrHint(setting, true, kNew) != setting || dlss_models::SrHint(setting, false, kNew) != setting ||
         dlss_models::SrHint(setting, false, 0) != setting))
      ++wrong;
    // The game's own library has no L or M: never asked for them, and K is what Auto gets there.
    const int old = dlss_models::SrHint(setting, false, kGames);
    if (old != (setting == dlss_models::kAuto || setting > 11 ? 11 : setting)) ++wrong;
    // Before K (310.2) its own default; J came first.
    const int older = dlss_models::SrHint(setting, true, PackVersion(310, 1, 0, 0));
    if (older != (setting == 5 || setting == 10 ? setting : 0)) ++wrong;
  }
  // What is no choice is Auto, the default and first in the list.
  if (dlss_models::SrSetting(4) != -1 || dlss_models::SrSetting(6) != -1 || dlss_models::SrSetting(0) != 0 ||
      dlss_models::SrIndex(dlss_models::SrSetting(4)) != 0 || dlss_models::PreferK(0x1002, L"RTX 3070"))
    ++wrong;
  for (int i = 0; i < dlss_models::kSrCount; ++i)
    if (dlss_models::SrIndex(dlss_models::kSrChoices[i]) != i) ++wrong;
  for (int i = 0; i < dlss_models::kRrCount; ++i)
    if (dlss_models::RrIndex(dlss_models::kRrChoices[i]) != i) ++wrong;
  if (dlss_models::kSrChoices[0] != dlss_models::kAuto || dlss_models::kRrChoices[0] != kPresetAuto) ++wrong;
  using namespace npcmotion::dlss_probe;
  struct Params {
    std::map<std::string, unsigned> values;
    int Get(const char* name, unsigned* value) const {
      if (!values.contains(name)) return 0;
      *value = values.at(name);
      return 1;
    }
    void Set(const char* name, unsigned value) { values[name] = value; }
  } params;
  params.values[kSrKeys.front()] = 12;
  {
    const SrHints unrelated(3, &params, 11);
    const SrHints passthrough(kSuperSampling, &params, SrRequest(0, true, kNew));
    if (params.values.size() != 1 || params.values.at(kSrKeys.front()) != 12) ++wrong;
  }
  {
    const SrHints game(kSuperSampling, &params, 11);
    for (auto key : kSrKeys)
      if (params.values.at(key) != 11) ++wrong;
  }
  for (auto key : kSrKeys)
    if (params.values.at(key) != (key == kSrKeys.front() ? 12u : 0u)) ++wrong;
  for (auto key : kSrKeys) params.values[key] = 5;
  for (bool older : {false, true}) {
    {
      const SrHints auto_hint(kSuperSampling, &params, SrRequest(dlss_models::kAuto, older, kNew));
      for (auto key : kSrKeys)
        if (params.values.at(key) != (older ? 11u : 0u)) ++wrong;
    }
    for (auto key : kSrKeys)
      if (params.values.at(key) != 5) ++wrong;
    if (SrRequest(0, older, kGames) != kPreserveGame || SrRequest(5, older, kGames) != 5) ++wrong;
  }
  const struct {
    const char* text;
    uint32_t preset;
  } texts[] = {{"Auto", kPresetAuto}, {"", kPresetAuto}, {"d", kPresetD}, {"D", kPresetD},
               {"E", kPresetE},       {"F", kPresetF},   {"f", kPresetF}, {"G", kPresetAuto}};
  for (const auto& t : texts) {
    const bool ok = PresetFromText(t.text) == t.preset;
    wrong += ok ? 0 : 1;
    std::printf("  %s the ini's \"%s\" -> %u\n", ok ? "ok  " : "FAIL", t.text, PresetFromText(t.text));
  }
  // The model a library has: never one it does not know (310.3.0 takes F as B, a black picture).
  const struct {
    uint32_t preset;
    uint64_t version;
    uint32_t asked;
  } libraries[] = {
      {kPresetF, PackVersion(310, 9, 16, 0), kPresetF},    // ours
      {kPresetF, PackVersion(310, 9, 0, 0), kPresetF},     // the driver's own
      {kPresetF, PackVersion(310, 3, 0, 0), kInsteadOfF},  // the game's own
      {kPresetF, PackVersion(310, 8, 2, 0), kInsteadOfF},
      {kPresetE, PackVersion(310, 3, 0, 0), kPresetE},
      {kPresetE, PackVersion(310, 2, 1, 0), kPresetD},
      {kPresetD, PackVersion(310, 3, 0, 0), kPresetD},
      {kPresetF, PackVersion(3, 7, 20, 0), kPresetAuto},  // DLSS 3.7: its own default
      {kPresetF, 0, kPresetF},                            // not loaded yet: asked, checked after the creation
      {kPresetAuto, PackVersion(310, 3, 0, 0), kPresetAuto},
  };
  for (const auto& l : libraries) {
    std::string why;
    const uint32_t asked = PresetForLibrary(l.preset, l.version, &why);
    const bool ok = asked == l.asked && why.empty() == (asked == l.preset);
    wrong += ok ? 0 : 1;
    std::printf("  %s preset %c, library %llu.%llu.%llu -> %c %s\n", ok ? "ok  " : "FAIL", PresetLetter(l.preset),
                static_cast<unsigned long long>(l.version >> 48),
                static_cast<unsigned long long>(l.version >> 32 & 0xFFFF),
                static_cast<unsigned long long>(l.version >> 16 & 0xFFFF), PresetLetter(asked), why.c_str());
  }
  std::string why;
  const auto request = [&](uint64_t version) {
    return FeatureRequest(version, PresetForLibrary(RequestedPreset(kPresetAuto), version, &why));
  };
  if (request(PackVersion(310, 9, 16, 0)) != "RR runtime 310.9.16, requested F" ||
      request(PackVersion(310, 3, 0, 0)) != "RR runtime 310.3.0, requested D" ||
      request(PackVersion(3, 7, 20, 1)) != "RR runtime 3.7.20.1, requested NVIDIA default" ||
      request(0) != "RR runtime unknown, requested F")
    ++wrong;
  std::printf(wrong == 0 ? "PASS\n" : "FAIL\n");
  return wrong == 0 ? 0 : 1;
}
