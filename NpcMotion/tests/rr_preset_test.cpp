// Offline check of the Ray Reconstruction preset choice (src/rr_preset.hpp): the ini's text, and Auto on card names as
// DXGI gives them (GeForce, laptop, workstation and Titan names of each generation).
// SPDX-License-Identifier: MIT

#include "rr_preset.hpp"

#include <cstdio>
#include <string>

int main() {
  using namespace npcmotion::rr;
  int wrong = 0;
  const auto expect = [&](const char* name, char letter) {
    std::string why;
    const char got = PresetLetter(AutoPreset(name, &why));
    if (got != letter) ++wrong;
    std::printf("  %s %-44s -> %c (%s)\n", got == letter ? "ok  " : "FAIL", name, got, why.c_str());
  };
  expect("NVIDIA GeForce RTX 5070 Ti", 'F');
  expect("NVIDIA GeForce RTX 5090", 'F');
  expect("NVIDIA GeForce RTX 4090", 'F');
  expect("NVIDIA GeForce RTX 4060 Laptop GPU", 'F');
  expect("NVIDIA RTX 2000 Ada Generation", 'F');
  expect("NVIDIA RTX 6000 Ada Generation", 'F');
  expect("NVIDIA RTX PRO 6000 Blackwell Workstation Edition", 'F');
  expect("NVIDIA GeForce RTX 3090", 'D');
  expect("NVIDIA GeForce RTX 3060 Laptop GPU", 'D');
  expect("NVIDIA GeForce RTX 2080 Ti", 'D');
  expect("NVIDIA GeForce RTX 2060 SUPER", 'D');
  expect("NVIDIA RTX A4000", 'D');
  expect("NVIDIA RTX A2000 12GB", 'D');
  expect("Quadro RTX 6000", 'D');
  expect("NVIDIA TITAN RTX", 'D');
  expect("Some future card", 'F');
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
  std::printf(wrong == 0 ? "PASS\n" : "FAIL\n");
  return wrong == 0 ? 0 : 1;
}
