// SPDX-License-Identifier: MIT
#include "lighting_profile.hpp"

#include <cstdio>
#include <map>
#include <string>

#include "lamps.hpp"

namespace {
struct Ini {
  std::map<std::wstring, int> keys;
  int ReadIniInt(const wchar_t* key, int fallback) const {
    const auto it = keys.find(key);
    return it == keys.end() ? fallback : it->second;
  }
};
}  // namespace

int main() {
  using namespace ff7rt::lighting;
  int errors = 0, checks = 0;
  const auto check = [&](bool ok) {
    if (!ok && errors++ < 10) std::printf("failed at check %d\n", checks);
    ++checks;
  };
  // A cut changes four foreground lights to five. One common lamp
  // and one outside the new view should still contribute. Only the two
  // survivors may feed temporal lamp reuse on the first new frame.
  {
    using namespace ff7rt::lamps;
    const float clip[16] = {0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 1};
    const float zero[3] = {};
    const auto light = [](float x) {
      Lamp l = {};
      l.position[0] = x;
      l.inv_radius = 0.01f;
      l.color[0] = 1;
      l.spot_cos = -2;
      return l;
    };
    const std::vector<Lamp> a = {light(1000), light(70), light(-30), light(-10), light(10), light(30)};
    const std::vector<Lamp> b = {light(70), light(-40), light(-20), light(0), light(20), light(40)};
    for (bool cut : {false, true}) {
      KeptList list;
      Settings settings;
      settings.move_near = 0;     // (four gone and five come at once within a metre: lamps_test's "moved")
      settings.shot_seconds = 0;  // (the one out of view came 40 ms before the cut: lamps_test's "cut away")
      list.Update(a, clip, zero, zero, 1.0, settings);
      list.Update(a, clip, zero, zero, 1.02, settings);
      const auto previous = list.given();
      if (cut) list.NewView();
      list.Update(b, clip, zero, zero, 1.04, settings);
      check(list.stats().dropped_in_view == (cut ? 4u : 0u));
      check(list.lamps().size() == (cut ? 7u : 11u));
      check(list.remap().size() == previous.size() && previous.size() == 6);
      for (size_t i = 0; i < list.remap().size() && i < previous.size(); ++i) {
        const auto index = list.remap()[i];
        if (cut && previous[i].position[0] < 70) check(index == ~0u);
        else check(index < list.given().size() && SameLight(previous[i], list.given()[index]));
      }
      if (cut) {
        check(list.stats().gone == 4 && !list.stats().fading_out && !list.stats().fading_in);
        double power = 0;
        for (const auto& l : list.given()) power += l.color[0];
        check(power == 7);
        list.Update(b, clip, zero, zero, 1.06, settings);
        check(list.lamps().size() == 7);
      } else {
        // A one-frame cull during ordinary camera motion must still be tolerated.
        list.Update(a, clip, zero, zero, 1.06, settings);
        check(list.stats().came == 0);
      }
    }
  }
  constexpr DirectView ready{100, 1920, 1080};
  check(!DirectView{}.Lately(1) && !DirectView{}.Covers(1920, 1080));
  check(!DirectView{100, 1, 1}.Covers(1920, 1080));
  check(ready.Covers(1920, 1080) && !ready.Covers(1921, 1080) && !ready.Covers(1920, 1081));
  check(!ready.Covers(0, 1080) && !ready.Covers(1920, -1));
  // A frame of 4x frame generation that takes longer than the last: a fifth present before its lights are drawn.
  check(ready.Lately(101) && ready.Lately(105) && ready.Lately(108) && !ready.Lately(109));
  check(DirectView{0xFFFFFFFFu, 1920, 1080}.Lately(0x100000001ull));
  Ini old{{{L"Gi", 1}, {L"GiOn", 1}, {L"Reflections", 1}, {L"PathTraced", 1}, {L"ExperimentalLighting", 1}}};
  check(ReadProfile(old) == Profile{});
  old.keys[L"LightingMode"] = 9;
  old.keys[L"PathQuality"] = -1;
  check(ReadProfile(old) == Profile{});
  old.keys[L"LocalShadows"] = 0;
  check(ReadProfile(old).Checked(kSun) && !ReadProfile(old).Checked(kLocal));
  old.keys[L"Enabled"] = 0;
  check(!ReadProfile(old).enabled);
  for (int mask = 0; mask < 64; ++mask) {
    if (mask & kPathTracing) continue;
    for (int presets = 0; presets < 32; ++presets) {
      Profile p;
      p.effects = static_cast<uint8_t>(mask);
      int i = 0;
      for (auto bit : {kGi, kReflections, kShadows, kAo, kPathTracing}) p.SetQuality(bit, presets & (1 << i++));
      const auto initial = p;
      for (auto bit : {kSun, kLocal, kGi, kReflections, kAo}) check(p.Uses(bit) == ((mask & bit) != 0));
      check(p.AnyEffect() == (mask != 0));
      check(!p.Uses(kPathTracing));
      i = 0;
      for (auto bit : {kGi, kReflections, kShadows, kAo, kPathTracing}) {
        const bool high = (presets & (1 << i++)) != 0;
        check(p.Quality(bit) == high);
        check(p.UsesQuality(bit) == (high && (mask & bit) != 0));
      }
      Ini ini;
      Profile saved;
      const auto round_trip = [&] {
        SaveChanges(saved, p, [&](const wchar_t* key, int value) { ini.keys[key] = value; });
        saved = ReadProfile(ini);
        check(p == saved);
      };
      round_trip();
      p.Select(Mode::kPath, true);
      check(!p.Selected(Mode::kRay) && p.Selected(Mode::kPath));
      check(p.Uses(kPathTracing) && p.Uses(kGi) && p.Uses(kReflections));
      for (auto bit : {kGi, kReflections, kPathTracing}) check(p.UsesQuality(bit) == ((presets & 16) != 0));
      check(!p.UsesQuality(kShadows) && !p.UsesQuality(kAo));
      check(!p.Uses(kSun) && !p.Uses(kLocal) && !p.Uses(kAo));
      round_trip();
      p.Select(Mode::kPath, false);
      check(!p.enabled && p.Path());
      for (auto bit : {kSun, kLocal, kGi, kReflections, kAo, kPathTracing}) check(!p.Uses(bit) && !p.UsesQuality(bit));
      round_trip();
      p.enabled = true;  // F2 resumes the last renderer.
      check(p.Selected(Mode::kPath));
      p.Select(Mode::kRay, true);
      check(p == initial);
      round_trip();
      p.Check(kShadows, true);
      check(p.Uses(kSun) && p.Uses(kLocal));
      round_trip();
      p.Check(kShadows, false);
      check(!p.Uses(kSun) && !p.Uses(kLocal));
      round_trip();
    }
  }
  std::printf("lighting profiles: %d checks, %d errors\n", checks, errors);
  return errors == 0 ? 0 : 1;
}
