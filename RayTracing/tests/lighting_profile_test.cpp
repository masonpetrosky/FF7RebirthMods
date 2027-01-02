// SPDX-License-Identifier: MIT
#include "addon/lighting_profile.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "atmosphere/whereabouts.hpp"
#include "common/key_name.hpp"
#include "found_lamps_checks.hpp"
#include "gpu/frame_clock.hpp"
#include "lamp_lift_checks.hpp"
#include "lamps/lamps.hpp"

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
  for (int bits = 0; bits < 32; ++bits) {
    Ini settings;
    const Profile before{Mode::kPath, false, static_cast<uint8_t>(bits), 63};
    auto save = [&](const wchar_t* key, int value) { settings.keys[key] = value; };
    SaveChanges(Profile{}, before, save);
    auto quick = before;
    quick.ShadowsAndAo();
    check(quick.Selected(Mode::kRay) && quick.effects == (kShadows | kAo));
    check(quick.quality == (kGi | kReflections | kPathTracing));
    SaveChanges(before, quick, save);
    check(ReadProfile(settings) == quick);
    settings.keys[L"Enabled"] = 0;
    SaveChanges(quick, quick, save);
    check(!ReadProfile(settings).enabled);
    SaveChanges(quick, quick, save, true);
    check(ReadProfile(settings) == quick);
  }
  {
    Profile p;
    check(ProfileLabel(p, false) == "Path tracing | Performance");
    p.SetQuality(kPathTracing, true);
    check(ProfileLabel(p, false) == "Path tracing | Quality");
    p.enabled = false;
    check(ProfileLabel(p, false) == "Game lighting");
    p.ShadowsAndAo();
    check(ProfileLabel(p, true) == "RT shadows + AO | Performance");
    p.SetQuality(kAo, true);
    check(ProfileLabel(p, true) == "RT shadows + AO | Mixed");
    p.Check(kGi, true);
    p.Check(kReflections, true);
    check(ProfileLabel(p, false) == "Full RT | Performance");
    p.SetQuality(kAo, false);
    p.quality = kShadows | kGi | kReflections;
    check(ProfileLabel(p, false) == "Full RT | Quality");
    p.Check(kLocal, false);
    check(ProfileLabel(p, false) == "RT sun shadows + GI + reflections | Quality");
    p.effects = kLocal;
    check(ProfileLabel(p, false) == "RT local shadows | Quality");
    p.effects = 0;
    check(ProfileLabel(p, false) == "Game lighting");
  }
  // The labels in the lighting and DLSS panels follow remapped bindings too.
  check(ff7r::KeyName(0) == "unbound");
  check(ff7r::KeyName(113) == "F2");
  check(ff7r::KeyName(118) == "F7");
  check(ff7r::KeyName(VK_F24) == "F24");
  check(ff7r::KeyName('M') == "M");
  check(ff7r::KeyName(33) == "Page Up");
  check(ff7r::KeyName(34) == "Page Down");
  check(ff7r::KeyName(35) == "End");
  check(ff7r::KeyName(235) == "key 235");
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
  // Chapter 14: the camera follows a vehicle. A spotlight's cone clips the view but the smaller sphere used
  // to decide whether the game must draw it does not. Its old positions must not keep lighting the vehicle.
  {
    using namespace ff7rt::lamps;
    const float clip[16] = {0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 1};
    const Settings settings;
    const auto spot = [](float x, float y) {
      Lamp l{};
      l.position[0] = x;
      l.position[1] = y;
      l.inv_radius = 0.005f;
      l.source_radius = 25;
      l.spot_cos = 0.8f;
      l.direction[1] = -1;
      l.color[1] = 100000;
      return l;
    };
    KeptList list;
    for (int frame = 0; frame < 120; ++frame) {
      const float x = 35.0f * frame;
      const float pre[3] = {-x, 0, 0}, camera[3] = {x, 0, 0};
      if (frame < 2) list.NewView();
      list.Update({spot(x, -125), spot(x, 65)}, clip, pre, camera, frame / 60.0, settings);
      check(list.given().size() == 2 && list.stats().came == (frame ? 0u : 2u));
      if (frame)
        check(list.stats().moved == 2 && list.remap().size() == 2 && list.remap()[0] == 0 && list.remap()[1] == 1);
    }
    // Turning past two similar fixtures must keep both. One moving lamp elsewhere is evidence only if the
    // displacements agree and the edge light has the same shape. A cut cannot establish motion.
    const float zero[3] = {};
    const auto follow = [&](float travel, Lamp next, bool cut = false) {
      list.Clear();
      list.Update({spot(0, -125), spot(0, 65)}, clip, zero, zero, 0.0, settings);
      list.Update({spot(0, -125), spot(0, 65)}, clip, zero, zero, 0.02, settings);
      if (cut) list.NewView();
      list.Update({spot(travel, -125), next}, clip, zero, zero, 0.04, settings);
      return list.stats().came;
    };
    check(follow(30, spot(42, 65)) == 0);
    check(follow(0, spot(30, 65)) == 1);
    check(follow(30, spot(-30, 65)) == 1);
    check(follow(30, spot(0, 95)) == 1);
    check(follow(30, spot(100, 65)) == 1);
    Lamp other = spot(30, 65);
    other.spot_cos = 0.9f;
    check(follow(30, other) == 1);
    check(follow(30, spot(30, 65), true) == 2);

    // Budget extra rays only in cells that list a changing, broad, bright source. The count in the
    // same word must still mean exactly one lamp, even in a cell with the high bit set.
    const auto check_cells = [&](float source, float intensity, uint32_t mark, bool broad) {
      Lamp light = spot(0, 0);
      light.inv_radius = 1.0f / 2000;
      light.source_radius = source;
      light.color[1] = intensity;
      light.marked = mark;
      std::vector<uint8_t> bytes;
      GridStats grid;
      BuildGrid(&light, 1, &bytes, &grid);
      uint32_t listed = 0, boosted = 0;
      for (size_t k = 0; k < grid.dims[0] * grid.dims[1] * grid.dims[2]; ++k) {
        uint32_t word;
        std::memcpy(&word, bytes.data() + kGridHeaderBytes + 8 * k, sizeof(word));
        listed += (word & ~FF7RT_LAMP_CELL_BROAD) >> FF7RT_LAMP_CELL_OWN_SHIFT;
        boosted += (word & FF7RT_LAMP_CELL_BROAD) != 0;
      }
      check(listed > 0 && listed == grid.entries && boosted == (broad ? listed : 0u));
    };
    check_cells(500, 2e7f, FF7RT_LAMP_TELLS, true);
    check_cells(500, 2e7f, 0, false);
    check_cells(500, 2e7f, FF7RT_LAMP_TELLS | FF7RT_LAMP_NOT_DRAWN, false);
    check_cells(25, 2e7f, FF7RT_LAMP_TELLS, false);
    check_cells(500, 2e5f, FF7RT_LAMP_TELLS, false);
  }
  const auto check_named = [&](bool ok, const std::string& what) {
    if (!ok) std::printf("FAILED: %s\n", what.c_str());
    check(ok);
  };
  ff7rt::test::CheckLampLift(check_named);
  ff7rt::test::CheckFoundLamps(check_named);
  // The game's frames among the presents: with so many shown for each, every fifth frame a present late, one counts for
  // each. A loading screen's count again after a while, and the next frame's first at once.
  for (const int shown : {1, 2, 3, 4, 6}) {
    ff7rt::FrameClock clock;
    int counted = 0;
    for (int frame = 0; frame < 100; ++frame) {
      const int late = shown == 1 ? 0 : frame % 5 == 0 ? 1 : frame % 5 == 1 ? -1 : 0;
      for (int i = 0; i < shown + late; ++i) counted += clock.AtPresent(frame + 1);
    }
    check(counted == 100);
    int loading = 0;
    for (int i = 0; i < 200; ++i) loading += clock.AtPresent(100);
    check(loading > 180 && loading < 200);
    check(clock.AtPresent(101) && !clock.AtPresent(101));
  }
  constexpr DirectView ready{100, 1920, 1080};
  check(!DirectView{}.Lately(1) && !DirectView{}.Covers(1920, 1080));
  check(!DirectView{100, 1, 1}.Covers(1920, 1080));
  check(ready.Covers(1920, 1080) && !ready.Covers(1921, 1080) && !ready.Covers(1920, 1081));
  check(!ready.Covers(0, 1080) && !ready.Covers(1920, -1));
  check(ready.Lately(101) && ready.Lately(105) && ready.Lately(108) && !ready.Lately(109));
  check(DirectView{0xFFFFFFFFu, 1920, 1080}.Lately(0x100000001ull));
  const auto fresh = ReadProfile(Ini{});
  check(fresh == Profile{} && fresh.Selected(Mode::kPath));
  check(!fresh.UsesQuality(kPathTracing) && fresh.Uses(kReflections));
  check(fresh.effects == (kShadows | kAo));
  Ini preview{{{L"LightingMode", 1}, {L"RtWater", 1}, {L"RtReflections", 0}}};
  check(ReadProfile(preview).Selected(Mode::kRay) && !ReadProfile(preview).Uses(kReflections));
  preview.keys[L"RtReflections"] = 1;
  check(ReadProfile(preview).Uses(kReflections));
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
      p.mode = Mode::kRay;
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
  // Where the view is: on foot and by cuts within a scene it goes on; a flashback's stage and the way back from it are
  // far off, a load another place, and an evening that comes at the same place another sun (once each).
  {
    using Way = ff7rt::Arrival::Way;
    ff7rt::Whereabouts view;
    float at[3] = {-104000, -204000, 3750};
    const auto step = [&](float x, double seconds, float lux) {
      at[0] += x;
      return view.Step(at, seconds, lux);
    };
    const auto stays = [](const ff7rt::Arrival& a) { return a.way == Way::kOn && !a.arriving && !a.other_sun; };
    check(stays(step(0, 1.0 / 60, 115000)));  // the first frame
    for (int i = 0; i < 100; ++i) check(stays(step(8, 0.016, 115000.0f * (1 + 0.01f * float(i % 7)))));
    check(stays(step(3000, 0.016, 115000)));  // a cut within the scene
    check(stays(step(8, 5, 115000)));         // a menu
    ff7rt::Arrival a = step(3000, 5, 115000);
    check(a.way == Way::kLoad && a.arriving && !a.other_sun);
    for (uint32_t i = 0; i < ff7rt::Whereabouts::kArriving; ++i) a = step(0, 0.016, 115000);
    check(stays(a));
    for (const float lux : {0.0f, 115000.0f}) {
      a = step(lux == 0 ? 140000.0f : -140000.0f, 0.016, lux);
      check(a.way == Way::kCut && a.arriving && !a.other_sun && a.metres > 1399 && a.metres < 1401);
      for (uint32_t i = 1; i < 200; ++i) {
        a = step(1, 0.016, lux);
        check(a.way == Way::kOn && a.arriving == (i < ff7rt::Whereabouts::kArriving) && !a.other_sun);
      }
    }
    for (const auto& [lux, other] : {std::pair{20.0f, true}, std::pair{0.0f, true}, std::pair{3.0f, true},
                                     std::pair{4.0f, false}, std::pair{0.0f, true}, std::pair{0.0f, false}}) {
      a = step(2, 0.016, lux);
      check(a.way == Way::kOn && a.other_sun == other);
    }
  }
  std::printf("lighting profiles: %d checks, %d errors\n", checks, errors);
  return errors == 0 ? 0 : 1;
}
