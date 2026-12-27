// SPDX-License-Identifier: MIT
#pragma once

#include <array>

#include "dlss_models.hpp"

namespace npcmotion::dlss_probe {

// NVSDK_NGX_Feature_SuperSampling, followed by the six SR keys in nvsdk_ngx_defs.h.
// Rebirth owns this block and may pass it to other calls after CreateFeature returns.
constexpr int kSuperSampling = 1;
inline constexpr std::array kSrKeys = {"DLSS.Hint.Render.Preset.DLAA",
                                       "DLSS.Hint.Render.Preset.Quality",
                                       "DLSS.Hint.Render.Preset.Balanced",
                                       "DLSS.Hint.Render.Preset.Performance",
                                       "DLSS.Hint.Render.Preset.UltraPerformance",
                                       "DLSS.Hint.Render.Preset.UltraQuality"};

// Auto overwrites the game's explicit legacy E, also where the hint is the SDK default (zero).
// Only an explicit choice of the game's own leaves the application's six keys alone.
constexpr int kPreserveGame = -1;
constexpr int SrRequest(int setting, bool prefer_k, uint64_t library_version) {
  return setting == 0 ? kPreserveGame : dlss_models::SrHint(setting, prefer_k, library_version);
}

template <typename Params>
class SrHints {
 public:
  SrHints(int feature, Params* params, int hint) : params_(feature == kSuperSampling && hint >= 0 ? params : nullptr) {
    if (!params_) return;
    for (size_t i = 0; i < kSrKeys.size(); ++i) {
      // NGX has no single-key erase. Zero is the neutral value for an absent hint.
      if (params_->Get(kSrKeys[i], &old_[i]) != 1) old_[i] = 0;
      params_->Set(kSrKeys[i], static_cast<unsigned>(hint));
    }
  }
  ~SrHints() {
    if (params_)
      for (size_t i = 0; i < kSrKeys.size(); ++i) params_->Set(kSrKeys[i], old_[i]);
  }

  SrHints(const SrHints&) = delete;
  SrHints& operator=(const SrHints&) = delete;

 private:
  Params* params_;
  std::array<unsigned, kSrKeys.size()> old_{};
};

}  // namespace npcmotion::dlss_probe
