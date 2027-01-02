// The player's lighting choices. Shared by the overlay, frame capture, and the rendering callbacks.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace ff7rt::lighting {

enum class Mode : uint8_t { kRay = 1, kPath = 2 };
enum Effect : uint8_t {
  kSun = 1,
  kLocal = 2,
  kShadows = kSun | kLocal,
  kAo = 4,
  kGi = 8,
  kReflections = 16,
  kPathTracing = 32,
};

// One renderer, including while temporarily suspended with F2. A single atomic snapshot keeps a
// switch to path tracing from briefly enabling both pipelines or overwriting the RT checkboxes.
struct Profile {
  Mode mode = Mode::kPath;
  bool enabled = true;
  uint8_t effects = kShadows | kAo;
  uint8_t quality = 0;

  constexpr bool Path() const { return mode == Mode::kPath; }
  constexpr bool Selected(Mode choice) const { return enabled && mode == choice; }
  constexpr void Select(Mode choice, bool on) {
    if (on) mode = choice;
    if (mode == choice) enabled = on;
  }
  constexpr bool Checked(Effect effect) const { return (effects & effect) != 0; }
  constexpr void Check(Effect effect, bool on) {
    effects = static_cast<uint8_t>(on ? effects | effect : effects & ~effect);
  }
  constexpr bool Uses(Effect effect) const {
    if (!enabled) return false;
    if (Path()) return effect == kPathTracing || effect == kGi || effect == kReflections;
    return effect != kPathTracing && Checked(effect);
  }
  constexpr bool AnyEffect() const { return (effects & (kShadows | kAo | kGi | kReflections)) != 0; }
  constexpr bool Quality(Effect effect) const { return (quality & effect) != 0; }
  // The overlay remembers every choice. A disabled effect cannot spend
  // rays or raise the refresh rate of a cache shared by other effects.
  constexpr bool UsesQuality(Effect effect) const { return Uses(effect) && Quality(Path() ? kPathTracing : effect); }
  constexpr void SetQuality(Effect effect, bool high) {
    quality = static_cast<uint8_t>(high ? quality | effect : quality & ~effect);
  }
  constexpr bool operator==(const Profile&) const = default;
  constexpr void ShadowsAndAo() {
    Select(Mode::kRay, true);
    effects = kShadows | kAo;
    SetQuality(kShadows, false);
    SetQuality(kAo, false);
  }
};

// Name only the effects in use. When GI and reflections supply occlusion, the
// separate AO setting is remembered but does not affect the displayed preset.
inline std::string ProfileLabel(Profile p, bool separate_ao) {
  if (!p.enabled || (!p.Path() && !p.AnyEffect())) return "Game lighting";
  if (p.Path()) return p.Quality(kPathTracing) ? "Path tracing | Quality" : "Path tracing | Performance";

  if (!separate_ao) p.Check(kAo, false);
  if (!p.AnyEffect()) return "Game lighting";
  std::string label = "RT";
  if (p.effects == (kShadows | kGi | kReflections)) {
    label = "Full RT";
  } else {
    const auto add = [&](const char* effect) {
      label += label == "RT" ? " " : " + ";
      label += effect;
    };
    if (p.Checked(kShadows)) add(!p.Checked(kSun) ? "local shadows" : !p.Checked(kLocal) ? "sun shadows" : "shadows");
    if (p.Checked(kAo)) add("AO");
    if (p.Checked(kGi)) add("GI");
    if (p.Checked(kReflections)) add("reflections");
  }
  const int high = p.quality & p.effects;
  label += !high ? " | Performance" : high == p.effects ? " | Quality" : " | Mixed";
  return label;
}

// UI and capture callbacks edit the requested snapshot. Only the present
// thread publishes it to rendering callbacks after device initialization.
class ProfileState {
 public:
  void Initialize(Profile value) {
    requested_ = value;
    active_ = value;
  }
  Profile Requested() const { return requested_.load(); }
  Profile Active() const { return active_.load(std::memory_order_relaxed); }
  bool Request(Profile before, Profile after) { return requested_.compare_exchange_strong(before, after); }
  void Toggle() {
    auto before = Requested();
    for (;;) {
      auto after = before;
      after.enabled = !before.enabled;
      if (requested_.compare_exchange_weak(before, after)) return;
    }
  }
  Profile Publish(Profile& next) {
    next = Requested();
    return active_.exchange(next);
  }

 private:
  static_assert(std::atomic<Profile>::is_always_lock_free);
  std::atomic<Profile> requested_{}, active_{};
};

// How many frames ago the work of "the last frame" may have run. (Presents, as frame_clock.hpp counts them: the frames
// of the game's. A frame's passes may still be recorded when the next one's first are, on other threads.)
inline constexpr uint32_t kPresentsLately = 8;

// Direct lighting replaces draws that precede SampleGI. A successful run up to
// the composite (including descriptor lookup and buffer sizing) arms the next
// view. A 1x1 pipeline warm-up, a bigger viewport and stale frames cannot arm it.
struct DirectView {
  uint32_t present = 0;
  uint16_t width = 0, height = 0;

  constexpr bool Lately(uint64_t now) const {
    return width && height && static_cast<uint32_t>(now) - present <= kPresentsLately;
  }
  constexpr bool Covers(float w, float h) const { return w > 0 && h > 0 && w <= width && h <= height; }
  constexpr bool operator==(const DirectView&) const = default;
};

// Old experimental INIs contained several switches that meant "prepare the renderer" and used
// overlapping shortcuts. Only the new names opt into the new renderers. Preserve the old shadow
// split until the user changes the combined checkbox.
template <class Ini>
Profile ReadProfile(const Ini& ini) {
  Profile p;
  p.enabled = ini.ReadIniInt(L"Enabled", 1) != 0;
  p.mode = ini.ReadIniInt(L"LightingMode", 2) == 1 ? Mode::kRay : Mode::kPath;
  p.Check(kSun, ini.ReadIniInt(L"SunShadows", 1) != 0);
  p.Check(kLocal, ini.ReadIniInt(L"LocalShadows", 1) != 0);
  p.Check(kAo, ini.ReadIniInt(L"RtAo", 1) != 0);
  p.Check(kGi, ini.ReadIniInt(L"RtGi", 0) == 1);
  p.Check(kReflections, ini.ReadIniInt(L"RtReflections", 0) == 1);
  p.SetQuality(kGi, ini.ReadIniInt(L"GiQuality", 0) == 1);
  p.SetQuality(kReflections, ini.ReadIniInt(L"ReflectionQuality", 0) == 1);
  p.SetQuality(kShadows, ini.ReadIniInt(L"ShadowQuality", 0) == 1);
  p.SetQuality(kAo, ini.ReadIniInt(L"AoQuality", 0) == 1);
  p.SetQuality(kPathTracing, ini.ReadIniInt(L"PathQuality", 0) == 1);
  return p;
}

template <class Save>
void SaveChanges(Profile before, Profile p, Save save, bool explicit_mode = false) {
  // A preset explicitly selects a mode even if a session hotkey already activated it.
  if (explicit_mode || before.mode != p.mode) save(L"LightingMode", static_cast<int>(p.mode));
  if (explicit_mode || before.enabled != p.enabled || before.mode != p.mode) save(L"Enabled", p.enabled);
  const auto effect = [&](Effect bit, const wchar_t* key) {
    if (before.Checked(bit) != p.Checked(bit)) save(key, p.Checked(bit));
  };
  effect(kGi, L"RtGi");
  effect(kReflections, L"RtReflections");
  effect(kSun, L"SunShadows");
  effect(kLocal, L"LocalShadows");
  effect(kAo, L"RtAo");
  const auto preset = [&](Effect bit, const wchar_t* key) {
    if (before.Quality(bit) != p.Quality(bit)) save(key, p.Quality(bit));
  };
  preset(kGi, L"GiQuality");
  preset(kReflections, L"ReflectionQuality");
  preset(kShadows, L"ShadowQuality");
  preset(kAo, L"AoQuality");
  preset(kPathTracing, L"PathQuality");
}

}  // namespace ff7rt::lighting
