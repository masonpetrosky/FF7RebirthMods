// Super Resolution's GPU preference is separate. RR Auto requests NVIDIA's default model for
// 310.9.16, with the older runtime guard below. See docs/ray-reconstruction.md.
// SPDX-License-Identifier: MIT

#pragma once

#include <cctype>
#include <cstdint>
#include <string>

namespace npcmotion::rr {

// NVSDK_NGX_RayReconstruction_Hint_Render_Preset values (nvsdk_ngx_defs_dlssd.h, SDK 310.9.16).
constexpr uint32_t kPresetAuto = 0, kPresetD = 4, kPresetE = 5, kPresetF = 6;

// The ini's text: "Auto" (or empty, or anything else), "D", "E" or "F" (letters in either case).
inline uint32_t PresetFromText(const std::string& text) {
  if (text.size() != 1) return kPresetAuto;
  switch (std::toupper(static_cast<unsigned char>(text[0]))) {
    case 'D':
      return kPresetD;
    case 'E':
      return kPresetE;
    case 'F':
      return kPresetF;
    default:
      return kPresetAuto;
  }
}

inline char PresetLetter(uint32_t preset) {
  return preset == kPresetD ? 'D' : preset == kPresetE ? 'E' : preset == kPresetF ? 'F' : '?';
}

constexpr uint32_t RequestedPreset(uint32_t setting) {
  return setting == kPresetD || setting == kPresetE ? setting : kPresetF;
}

// A Ray Reconstruction library's version, packed: 310.3.0.0 -> PackVersion(310, 3, 0, 0); 0 when not known.
constexpr uint64_t PackVersion(uint64_t major, uint64_t minor, uint64_t build, uint64_t revision) {
  return major << 48 | minor << 32 | build << 16 | revision;
}

// Report the request made at creation. The driver can override it. A version of zero also covers
// two different libraries in the process, so never guess the runtime from the SDK or install folder.
inline std::string FeatureRequest(uint64_t version, uint32_t requested) {
  std::string result = "RR runtime ";
  if (version == 0) {
    result += "unknown";
  } else {
    result += std::to_string(version >> 48) + "." + std::to_string((version >> 32) & 0xffff) + "." +
              std::to_string((version >> 16) & 0xffff);
    if (version & 0xffff) result += "." + std::to_string(version & 0xffff);
  }
  result += ", requested ";
  if (requested == kPresetAuto) return result + "NVIDIA default";
  return result + PresetLetter(requested);
}

// The first versions known to have a model: F in 310.9 (310.9.0, the driver's own copy, and 310.9.16; 310.3.0 takes an
// F it does not know as B, the model before DLSS 4, and gives a black picture with specks: 2026-12-12), E and D in
// 310.3 (the game's own file), D in DLSS 4's first library, 310.1.
constexpr uint64_t kFirstWithF = PackVersion(310, 9, 0, 0), kFirstWithE = PackVersion(310, 3, 0, 0),
                   kFirstWithD = PackVersion(310, 1, 0, 0);
// What a library without F is asked for instead: D. Through the game's 310.3.0 on the path-traced mode's frames
// (RayTracing's rr_offline.sh, five scenes, 2026-12-13) E had more fireflies than D in four scenes and more jitter on
// the characters' metal in four; both had 1.5-4x F's fireflies (310.9.16).
constexpr uint32_t kInsteadOfF = kPresetD;

// The model to ask a library of `version` for in the place of `preset`: the same where it has it (or its version is not
// known yet), else the newest it has; below D, its own default. `why` is set when it differs.
inline uint32_t PresetForLibrary(uint32_t preset, uint64_t version, std::string* why) {
  if (version == 0 || preset == kPresetAuto) return preset;
  const auto has = [version](uint32_t p) {
    return p == kPresetF ? version >= kFirstWithF : p == kPresetE ? version >= kFirstWithE : version >= kFirstWithD;
  };
  if (has(preset)) return preset;
  const uint32_t instead = preset == kPresetF && has(kInsteadOfF) ? kInsteadOfF
                           : has(kPresetD)                        ? kPresetD
                                                                  : kPresetAuto;
  *why = std::string("the library has no preset ") + PresetLetter(preset) + " (F from 310.9 on, E from 310.3)";
  return instead;
}

}  // namespace npcmotion::rr
