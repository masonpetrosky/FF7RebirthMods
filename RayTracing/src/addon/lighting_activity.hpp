// Evidence that this device has rendered a lighting pass. Present numbers start at one.
// SPDX-License-Identifier: MIT
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

#include "addon/lighting_profile.hpp"
#include "direct/sun_scale.hpp"

namespace ff7rt::addon {

// The sun our light shines (step 2a): its DeferredLightUniforms' Color (lux) and Direction (toward it), read on the CPU
// at each of its light draws (whether our sun pass runs or not); seen once any was read.
struct SunLight {
  float color[3] = {};
  float to_sun[3] = {0, 0, 1};
  float rows[28] = {};                // full 112-byte DeferredLightUniforms (stage 7: GameSunRadiance + SourceRadius)
  ff7rt::SunScale scale;              // what the game leaves of it in this view
  uint32_t view_frame = 0xFFFFFFFFu;  // the View's frame it was drawn in (all ones: not known)
  uint64_t last_present = 0;
  bool seen = false;
};

enum class LightingPass { Sun, Ao, Reflections, Direct, Gi, Local, LevelShadow, Count };

class LightingActivity {
 public:
  void Mark(LightingPass pass, uint64_t present) {
    stamps_[static_cast<unsigned>(pass)].store(present, std::memory_order_relaxed);
  }
  bool Recent(LightingPass pass, uint64_t present) const {
    const auto at = Stamp(pass);
    return at != 0 && present - at <= lighting::kPresentsLately;
  }
  bool Rendered(uint64_t frame) const {
    // The shadow map alone is not a lighting pass for Ray Reconstruction.
    for (auto pass : {LightingPass::Direct, LightingPass::Gi, LightingPass::Local, LightingPass::Sun, LightingPass::Ao,
                      LightingPass::Reflections})
      if (Stamp(pass) == frame && frame) return true;
    return false;
  }
  SunLight Sun() const {
    std::lock_guard lock(mutex_);
    return sun_;
  }
  void RecordSun(const SunLight& sun) {
    std::lock_guard lock(mutex_);
    sun_ = sun;
  }
  // Called after the worker stops, before DeviceStartup accepts the next device.
  void Reset() {
    for (auto& stamp : stamps_) stamp.store(0, std::memory_order_relaxed);
    RecordSun({});
  }

 private:
  uint64_t Stamp(LightingPass pass) const {
    return stamps_[static_cast<unsigned>(pass)].load(std::memory_order_relaxed);
  }
  std::atomic<uint64_t> stamps_[static_cast<unsigned>(LightingPass::Count)]{};
  mutable std::mutex mutex_;
  SunLight sun_;
};

}  // namespace ff7rt::addon
