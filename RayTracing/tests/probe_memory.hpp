// How long the probes keep a light that is gone (probes.hlsl, Blend: each texel's memory), on a closed room with a
// window as the only light: few of a probe's rays find it, the noise in which a change is hardest to tell. The room
// comes with a wide window and with most of it walled up, as a cave whose walls the game draws only once the camera
// looks their way. What of the light outside the probes behind a wall one face thick bring into a room without a window
// (probes_common.hlsli, ProbeOutside). And the daylight, held to what the game's bake has in the room however much of
// it lies open in our scene (bake_light.hlsli, DayBrings): the sky's and the sun's, straight in or off what stands in a
// brighter place, and none of the sun's where the artists take it off the region (SunWithin); a lamp's light passes
// whole. And what the room lacks of the least light it should have (ProbeLacks), by the lamps in it.
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "bake_cells.hpp"
#include "gpu.hpp"
#include "lamp_marks.h"
#include "lamps.hpp"
#include "probes.hpp"
#include "scene_fit.hpp"
#include "sky_buffer.hpp"
#include "textures.hpp"

namespace ff7rt::test {

struct MemoryScenes {
  D3D12_GPU_VIRTUAL_ADDRESS wide, narrow;  // the room round the origin, its window of 4 m2 and of 1 m2
  D3D12_GPU_VIRTUAL_ADDRESS thin;          // without a window, and without the walls' outer faces
  D3D12_GPU_VIRTUAL_ADDRESS open;          // without the wall ahead
  float half;                              // from its middle to a wall, cm
  float window;                            // from its axis to the wide window's middle, across and up
};

// What the passes ask for besides their scene: nothing of the game's, and a sky of `nits`.
struct BareInputs {
  Microsoft::WRL::ComPtr<ID3D12Resource> nothing, fit, sky;
  gi::LightInputs in;

  BareInputs(Gpu& gpu, ID3D12Resource* view, float nits) {
    nothing.Attach(gpu.Upload(std::vector<uint32_t>(1024, 0)));
    fit.Attach(gpu.Uav(scene_fit::BufferBytes(8, 8)));
    std::vector<float> sky_words(32, 0.0f);  // (sky_level.hlsli; the bake's grid has no header there)
    for (int i = 0; i < 3; ++i) sky_words[i] = nits;
    sky_words[3] = 1;
    sky.Attach(UploadSky(gpu, sky_words));
    in.view = view->GetGPUVirtualAddress();
    in.records = in.uv_soup = in.masks = in.albedo_records = in.albedo_tiles = in.section_albedo = in.soup =
        nothing->GetGPUVirtualAddress();
    in.sky_level = sky->GetGPUVirtualAddress();
    in.fit = fit->GetGPUVirtualAddress();
    in.environment_instances = 2;
  }
};

inline void CheckProbeMemory(Gpu& gpu, Checks& check, ID3D12Resource* view, const MemoryScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  probes::Settings settings;
  std::string why;
  if (!probes::Initialize(gpu.device, probes::UpdatedCount(settings), probes::kMaxRays, &why)) {
    check(false, "the probes' memory: " + why);
    return;
  }
  BareInputs bare(gpu, view, 1000);
  gi::LightInputs& in = bare.in;
  const float camera[3] = {};
  uint32_t frame = 0, lamp_count = 0;
  D3D12_GPU_VIRTUAL_ADDRESS lamps = 0;
  const auto run = [&](D3D12_GPU_VIRTUAL_ADDRESS scene, uint32_t updates) {
    in.tlas = scene;
    for (uint32_t i = 0; i < updates * settings.periods[0]; ++i, ++frame) {
      in.frame = frame;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        probes::RecordBegin(list);
        probes::RecordUpdate(list, in, camera, frame, settings, lamps, lamp_count);
        probes::RecordEnd(list);
      });
    }
  };
  // The light of the room's probes a metre and more from its walls, texel by texel.
  int origins[probes::kCascades][3];
  probes::Place(camera, origins);
  std::vector<uint32_t> room;
  std::vector<std::array<double, 3>> stands;  // where, cm
  std::vector<bool> deep_in;                  // (at the end away from the window)
  const int reach = static_cast<int>(scenes.half / 100) - 1;
  for (int z = -reach; z <= reach; ++z)
    for (int y = -reach; y <= reach; ++y)
      for (int x = -reach; x <= reach; ++x) {
        const int cell[3] = {x, y, z};
        uint32_t slot[3];
        bool held = true;
        for (int a = 0; a < 3; ++a) {
          held = held && cell[a] >= origins[0][a] && cell[a] < origins[0][a] + probes::kDims[a];
          slot[a] = static_cast<uint32_t>(((cell[a] % probes::kDims[a]) + probes::kDims[a]) % probes::kDims[a]);
        }
        if (!held) continue;
        room.push_back((slot[2] * probes::kDims[1] + slot[1]) * probes::kDims[0] + slot[0]);
        deep_in.push_back(x <= -2);
        stands.push_back({x * 100.0, y * 100.0, z * 100.0});
      }
  constexpr uint32_t kTexels = probes::kIrradianceInside * probes::kIrradianceInside;
  const auto light = [&](uint32_t channel = 1) {  // (3: the daylight before any is held back, BringsCode's byte)
    const auto maps =
        gpu.Read(probes::IrradianceBuffer(), size_t{probes::kProbesPerCascade} * probes::kIrradianceBytes);
    std::vector<float> values;
    values.reserve(room.size() * kTexels);
    for (const uint32_t p : room)
      for (uint32_t t = 0; t < kTexels; ++t) {
        const uint32_t texel =
            (t / probes::kIrradianceInside + 1) * probes::kIrradianceSide + t % probes::kIrradianceInside + 1;
        uint16_t half;
        std::memcpy(&half, maps.data() + size_t{p} * probes::kIrradianceBytes + texel * 8 + size_t{2} * channel, 2);
        const uint32_t brings = half & 255u;
        values.push_back(channel < 3    ? HalfToFloat(half)
                         : brings == 0u ? 0.0f
                                        : std::exp2(static_cast<float>(brings - 1) * (26.0f / 254) - 10));
      }
    return values;
  };
  const auto mean = [](const std::vector<float>& values) {
    double sum = 0;
    for (const float v : values) sum += v;
    return sum / static_cast<double>(std::max<size_t>(values.size(), 1));
  };
  // Each window's light once settled, and how much each texel moves about its own mean meanwhile: with many rays, and
  // then with as many as in play.
  const auto settled = [&](D3D12_GPU_VIRTUAL_ADDRESS scene, const char* name) {
    settings.rays = probes::kMaxRays;
    run(scene, 300);
    double wanted = 0;
    for (int look = 0; look < 8; ++look) {
      run(scene, 25);
      wanted += mean(light()) / 8;
    }
    settings.rays = probes::Settings{}.rays;
    run(scene, 300);
    std::vector<double> sum(room.size() * kTexels), square(sum.size());
    constexpr int kLooks = 24;
    for (int look = 0; look < kLooks; ++look) {
      run(scene, 5);
      const auto now = light();
      for (size_t i = 0; i < now.size(); ++i) {
        sum[i] += now[i];
        square[i] += double{now[i]} * now[i];
      }
    }
    std::vector<double> moves(sum.size());
    double level = 0;
    for (size_t i = 0; i < sum.size(); ++i) {
      const double m = sum[i] / kLooks;
      moves[i] = std::sqrt(std::max(square[i] / kLooks - m * m, 0.0)) / std::max(m, 1e-6);
      level += m;
    }
    std::nth_element(moves.begin(), moves.begin() + static_cast<ptrdiff_t>(moves.size() / 2), moves.end());
    const double middle = moves[moves.size() / 2];
    level /= static_cast<double>(sum.size());
    std::printf("The probes' memory, %s: %.4g nits (%.4g by %u rays), a texel moves by %.2f%% over 120 updates\n", name,
                level, wanted, probes::kMaxRays, 100 * middle);
    check(level > 0.1 && middle < 0.025, std::string("a steady light drifts in the probes: ") + name);
    check(std::abs(level / wanted - 1) < 0.2, std::string("the probes' mean is off: ") + name);
    return level;
  };
  check(!room.empty(), "no probes in the room");
  const double narrow = settled(scenes.narrow, "the narrow window"), wide = settled(scenes.wide, "the wide window");
  check(wide > 1.8 * narrow, "the windows give the same light");
  // The shape of that light (light_shape.hlsli), as characters' shine asks for it: at every probe two metres and more
  // from the window most of it comes from there, and its mean is the texels'.
  {
    const auto shapes = gpu.Read(probes::IrradianceBuffer(), size_t{probes::kProbesPerCascade} * probes::kShapeBytes,
                                 size_t{probes::kProbes} * (probes::kIrradianceBytes + probes::kMomentsBytes));
    const auto texels = light();
    double away = 0, one_sided = 0, level = 0, right_level = 0, n = 0;
    for (size_t i = 0; i < room.size(); ++i) {
      const auto number = [&](size_t k) {
        uint16_t half;
        std::memcpy(&half, shapes.data() + size_t{room[i]} * probes::kShapeBytes + 2 * k, 2);
        return double{HalfToFloat(half)};
      };
      const double window[3] = {scenes.half - stands[i][0], scenes.window - stands[i][1], scenes.window - stands[i][2]};
      const double distance = std::hypot(window[0], window[1], window[2]);
      if (distance < 200) continue;
      const double from[3] = {number(3), number(10), number(11)};  // (green's; StoreShape's order)
      const double length = std::hypot(from[0], from[1], from[2]);
      const double cosine = (from[0] * window[0] + from[1] * window[1] + from[2] * window[2]) / (length * distance);
      away += std::acos(std::clamp(cosine, -1.0, 1.0)) * 57.2958;
      one_sided += length;
      level += number(2);
      for (size_t t = 0; t < kTexels; ++t) right_level += double{texels[i * kTexels + t]} / kTexels;
      ++n;
    }
    std::printf(
        "The shape of the light by the wide window, %.0f probes: %.1f degrees off it, %.2f of it one-sided, "
        "its mean %.4g nits (the texels' %.4g)\n",
        n, away / n, one_sided / n, level / n, right_level / n);
    check(n > 50 && away / n < 12 && one_sided / n > 0.3, "the light's shape does not point to the window");
    check(std::abs(level / right_level - 1) < 0.05, "the light's shape has another level than the texels");
  }
  const auto left = [&](double from, double to) { return (mean(light()) - to) / (from - to); };
  // The window walled up, then open again: how much of the way is left after 30, 60, 120 and 240 updates.
  for (const bool darker : {true, false}) {
    const double from = darker ? wide : narrow, to = darker ? narrow : wide;
    double after[4];
    for (int i = 0; i < 4; ++i) {
      run(darker ? scenes.narrow : scenes.wide, i == 0 ? 30 : 30u << (i - 1));
      after[i] = left(from, to);
    }
    std::printf("The probes' memory, %s: left after 30, 60, 120, 240 updates: %.2f %.2f %.2f %.2f\n",
                darker ? "darker" : "brighter", after[0], after[1], after[2], after[3]);
    check(after[1] < 0.55 && after[2] < 0.35 && std::abs(after[3]) < 0.25,
          darker ? "light that is gone stays in the probes" : "new light is slow to reach the probes");
  }
  // From next to nothing: the window opened on a sky two thousand times as bright, as where a door opens on the day.
  {
    const BareInputs night(gpu, view, 0.5f);
    const auto day = in.sky_level;
    in.sky_level = night.in.sky_level;
    probes::LightChanged();
    run(scenes.wide, 400);
    const double dark = mean(light());
    in.sky_level = day;
    double after[3];
    for (double& now : after) {
      run(scenes.wide, 30);
      now = mean(light()) / wide;
    }
    std::printf(
        "The probes' memory, the day let in: from %.4f of its light, %.2f %.2f %.2f after 30, 60 and 90 updates\n",
        dark / wide, after[0], after[1], after[2]);
    check(dark < 0.01 * wide && after[1] > 0.7 && after[2] > 0.8 && after[2] < 1.25,
          "the day let into a dark room is slow to reach the probes");
  }
  // By the caller's word the means start again.
  settled(scenes.narrow, "the narrow window again");
  probes::LightChanged();
  run(scenes.wide, 24);
  const double kept = left(narrow, wide);
  std::printf("The probes' memory, told of it: left after 24 updates: %.2f\n", kept);
  check(std::abs(kept) < 0.15, "the probes do not start again when told");
  // The room without a window or outer faces: the probes behind its walls stand in the open. The game's bake says which
  // those are.
  float region = 0;  // the share of the sun that the artists take off the region
  float least = 0;   // the least light of a room, as a share of the artists'
  float sky_nits = 1000;
  const auto grid = [&](float inside, float at_the_end = 0) {  // (at_the_end: the far end's own, 0 the same)
    auto made = MakeBakeGrid(4000, bake_grid::kDayMore, bake_grid::kDayShut, 10 * bake_grid::kDayShut,
                             [&](uint32_t, const float at[3], float nits[6]) {
                               const bool within =
                                   std::max({std::fabs(at[0]), std::fabs(at[1]), std::fabs(at[2])}) < scenes.half;
                               for (int i = 0; i < 6; ++i)
                                 nits[i] = !within ? 4000 : at_the_end > 0 && at[0] < -100 ? at_the_end : inside;
                             });
    const float level[13] = {sky_nits, sky_nits, sky_nits, 1, 0, 0, 0, 0, 0, 0, 0, region, least};
    std::memcpy(made.data(), level, sizeof(level));
    return UploadSky(gpu, made);
  };
  ComPtr<ID3D12Resource> dark, day;
  dark.Attach(grid(0.1f));
  day.Attach(grid(4000));
  double leaks[2];
  for (const bool known : {false, true}) {
    in.sky_level = (known ? dark : day)->GetGPUVirtualAddress();
    probes::LightChanged();
    run(scenes.thin, 400);
    leaks[known] = mean(light());
  }
  std::printf("The probes behind a thin wall, a sky of 1000 nits: %.3g nits in the room, %.3g with the bake's word\n",
              leaks[0], leaks[1]);
  check(leaks[0] > 3, "the thin room lets nothing through: no test");
  check(leaks[1] < 0.2 * leaks[0], "the light outside comes through a thin wall by the probes behind it");
  // The day through a hole in our scene (a sky of 1000 nits), each probe's brightest side: a window or a whole wall not
  // there, about twice the bake's own 2 nits and what the walls make of that (a hundred times as much without the
  // bake's word). And all of it through a window where the bake has it.
  const auto brightest = [&](const std::vector<float>& now, bool at_the_end = false) {
    double sum = 0, probes_in = 0;
    for (size_t p = 0; p < room.size(); ++p) {
      if (at_the_end && !deep_in[p]) continue;
      sum += *std::max_element(now.begin() + static_cast<ptrdiff_t>(p * kTexels),
                               now.begin() + static_cast<ptrdiff_t>((p + 1) * kTexels));
      ++probes_in;
    }
    return sum / std::max(probes_in, 1.0);
  };
  const auto daylight = [&](D3D12_GPU_VIRTUAL_ADDRESS scene, float inside, float at_the_end = 0) {
    ComPtr<ID3D12Resource> bake;
    bake.Attach(grid(inside, at_the_end));
    in.sky_level = bake->GetGPUVirtualAddress();
    probes::LightChanged();
    run(scene, 250);
    return std::pair{brightest(light(), at_the_end > 0), brightest(light(3), at_the_end > 0)};
  };
  constexpr float kInside = 2;
  const struct {
    const char* name;
    D3D12_GPU_VIRTUAL_ADDRESS scene;
  } holes[] = {{"a small window", scenes.narrow}, {"a wide one", scenes.wide}, {"a wall not there", scenes.open}};
  for (const auto& hole : holes) {
    const double whole = daylight(hole.scene, 4000).first;
    const auto [held, brings] = daylight(hole.scene, kInside);
    const double right = daylight(hole.scene, 39).first;  // (just shut off still: under 1% of the open's 4000)
    std::printf("Daylight through %s: %.4g nits, %.3g (of %.4g) where the bake has %.3g, %.4g where it has 39\n",
                hole.name, whole, held, brings, kInside, right);
    check(held > 0.5 * kInside && held < 5 * kInside,
          std::string("the bake does not bound the day through ") + hole.name);
    check(brings > 0.75 * whole && brings < 1.6 * whole,
          std::string("the probes miscount the day through ") + hole.name);
    check(right < 1.05 * whole && (hole.scene == scenes.open || right > 0.8 * whole),
          std::string("the bake holds back its own daylight through ") + hole.name);
  }
  // The far end of the room a dark place, as deep in a mine: the light off the walls near the window, which the bake
  // has eighty times as bright, is the day's there too. And the sun, in through the wall that is not there.
  constexpr float kDeep = 0.5f;
  for (const bool sunny : {false, true}) {
    if (sunny) {
      const float to_sun[3] = {0.8f, 0.36f, 0.48f}, lux[3] = {12000, 12000, 12000};
      std::memcpy(in.to_sun, to_sun, sizeof(to_sun));
      std::memcpy(in.sun_color, lux, sizeof(lux));
    }
    for (const auto& hole : holes) {
      const auto [deep, brings] = daylight(hole.scene, 39, kDeep);
      const double whole = daylight(hole.scene, kInside).first;
      std::printf(
          "Daylight through %s%s: %.3g nits (of %.4g) at the far end, where the bake has %.3g; %.3g where it "
          "has %.3g all over\n",
          hole.name, sunny ? ", the sun in it" : "", deep, brings, kDeep, whole, kInside);
      check(deep > 0.5 * kDeep && deep < 5 * kDeep,
            std::string("the day off brighter walls floods a dark place, ") + hole.name);
      check(whole > 0.5 * kInside && whole < 5 * kInside,
            std::string("the bake does not bound the sun through ") + hole.name);
    }
  }
  // The sun through the wall that is not there, where the artists have none in the region: little where the bake calls
  // the place shut off from the day (what falls beside the opening, where it is half open), and the whole of it where
  // that is as open as the ground outside.
  sky_nits = 1;
  // The sun that comes on in the dark, as after a load: the probes come up to its light at once and never beyond it.
  {
    ComPtr<ID3D12Resource> bake;
    bake.Attach(grid(4000));
    in.sky_level = bake->GetGPUVirtualAddress();
    const auto shines = [&](float nits) {
      const float lux[3] = {nits, nits, nits};
      std::memcpy(in.sun_color, lux, sizeof(lux));
    };
    shines(0);
    run(scenes.open, 400);
    shines(12000);
    double up[8];
    int done = 0;
    for (int look = 0; look < 8; ++look) {
      run(scenes.open, (5 << look) - done);
      done = 5 << look;
      up[look] = mean(light());
    }
    std::printf("The sun comes on: %.4g nits after 640 updates; after 5, 10, 20, 40, 80, 160 of them", up[7]);
    for (int look = 0; look < 6; ++look) std::printf(" %.2f", up[look] / up[7]);
    std::printf(" of that\n");
    check(up[7] > 100, "no sun gets into the open room: no test");
    check(up[1] > 0.8 * up[7], "a new sun is slow to reach the probes");
    check(*std::max_element(up, up + 7) < 1.05 * up[7], "the probes shoot beyond a new sun's light");
  }
  for (const bool open : {false, true}) {
    const float inside = open ? 4000 : kInside;
    double light_by[3];
    for (int i = 0; i < 3; ++i) {  // no sun, the region without one, the sun
      const float lux[3] = {i > 0 ? 12000.0f : 0.0f, i > 0 ? 12000.0f : 0.0f, i > 0 ? 12000.0f : 0.0f};
      std::memcpy(in.sun_color, lux, sizeof(lux));
      region = i == 1 ? 1.0f : 0.0f;
      light_by[i] = daylight(scenes.open, inside).second;
    }
    std::printf("The day in the room, %s: %.4g nits with no sun, %.4g with none in the region, %.4g with it\n",
                open ? "open to it" : "shut off from it", light_by[0], light_by[1], light_by[2]);
    check(light_by[2] > 1.3 * light_by[0], "no sun gets into the room: no test");
    const double let_in = (light_by[1] - light_by[0]) / (light_by[2] - light_by[0]);
    check(open ? std::abs(let_in - 1) < 0.05 : let_in < 0.2,
          open ? "a region without a sun has none in the open" : "a region without a sun has one within");
  }
  sky_nits = 1000;
  // A lamp in the middle of the room: what it adds is the same whatever the bake has there.
  lamps::GameUniforms uniforms = {};
  uniforms.inv_radius = 1.0f / 1600;
  for (float& c : uniforms.color) c = 2e8f;
  uniforms.source_radius = 10;
  uniforms.spot_angles[0] = -2;
  lamps::Lamp lamp = {};
  check(lamps::FromUniforms(uniforms, &lamp), "the lamp in the room");
  double added[2];
  for (const bool dim : {false, true}) {
    lamps = 0, lamp_count = 0;
    const double without = daylight(scenes.wide, dim ? kInside : 4000).first;
    lamps = probes::UploadLamps(&lamp, 1), lamp_count = 1;
    added[dim] = daylight(scenes.wide, dim ? kInside : 4000).first - without;
  }
  std::printf("A lamp in the room adds %.4g nits, and %.4g where the bake has %.3g\n", added[0], added[1], kInside);
  check(added[0] > 1 && std::abs(added[1] / added[0] - 1) < 0.1, "the bake holds back a lamp's light");
  // What the room lacks (fill_light.hlsli, RoomLacks), without a window and with a sky that gives it nothing: all of it
  // in the dark, by a dim lamp what its light, straight and off the walls, falls short of the least, and nothing by a
  // bright one. The same at once in the first frame after a cut that took the lamp or brought it, and soon where it
  // goes out or comes on in play.
  {
    constexpr float kHas = 20, kLeast = 0.5f;
    constexpr uint8_t kNone = 0;
    least = kLeast;
    sky_nits = 1e-3f;
    for (float& c : in.sun_color) c = 0;
    ComPtr<ID3D12Resource> bake;
    bake.Attach(grid(kHas));
    in.sky_level = bake->GetGPUVirtualAddress();
    const auto lacks = [&] {
      const auto state = gpu.Read(probes::StateBuffer(), size_t{probes::kProbesPerCascade} * probes::kStateBytes);
      std::vector<double> values;
      for (const uint32_t p : room) values.push_back(state[size_t{p} * probes::kStateBytes + 31] / 255.0);
      return values;
    };
    // The lamp's light on every side of a probe (its own mean over the sides a quarter of what it is straight at it),
    // and what the probes have off the walls.
    const auto right_of = [&](double candela) {
      const auto texels = light();
      std::vector<double> values;
      for (size_t i = 0; i < room.size(); ++i) {
        const double d2 =
            std::max(stands[i][0] * stands[i][0] + stands[i][1] * stands[i][1] + stands[i][2] * stands[i][2], 1.0);
        const double window = std::pow(std::max(1 - std::pow(d2 / (1600.0 * 1600.0), 2), 0.0), 2);
        double off_walls = 0;
        for (size_t t = 0; t < kTexels; ++t) off_walls += double{texels[i * kTexels + t]} / kTexels;
        const double own = candela * 1e4 / d2 * window / (4 * 3.14159265) + off_walls;
        values.push_back(d2 < 100 * 100 ? -1 : std::clamp(1 - own / (kLeast * kHas), 0.0, 1.0));
      }
      return values;
    };
    const auto lit_by = [&](double candela, uint32_t marked) {
      for (float& c : lamp.color) c = static_cast<float>(candela * 1e4);  // (0: one gone, its mark alone)
      lamp.marked = marked;
      lamps = probes::UploadLamps(&lamp, 1), lamp_count = 1;
    };
    // [the mean of what they lack, the mean distance from what is right]
    const auto judge = [&](double candela) {
      const auto have = lacks(), right = right_of(candela);
      double sum = 0, off = 0, count = 0;
      for (size_t i = 0; i < have.size(); ++i) {
        if (right[i] < 0) continue;
        sum += have[i];
        off += std::abs(have[i] - right[i]);
        ++count;
      }
      return std::pair{sum / std::max(count, 1.0), off / std::max(count, 1.0)};
    };
    lamps = 0, lamp_count = kNone;
    probes::LightChanged();
    run(scenes.thin, 200);
    const auto [dark_lacks, dark_off] = judge(0);
    constexpr double kDimLamp = 500, kBrightLamp = 20000;  // cd
    lit_by(kDimLamp, 0);
    run(scenes.thin, 200);
    const auto [dim_lacks, dim_off] = judge(kDimLamp);
    lit_by(kBrightLamp, 0);
    run(scenes.thin, 200);
    const double bright_lacks = judge(kBrightLamp).first;
    std::printf(
        "What a room lacks of half the artists' %.3g nits: %.3f of it in the dark, %.3f (%.3f off) by a lamp of %.0f "
        "cd, "
        "%.3f by one of %.0f\n",
        kHas, dark_lacks, dim_lacks, dim_off, kDimLamp, bright_lacks, kBrightLamp);
    check(dark_lacks > 0.98 && dark_off < 0.02, "a dark room does not lack all of its light");
    check(dim_lacks > 0.2 && dim_lacks < 0.8 && dim_off < 0.08, "a dimly lit room lacks something else than it does");
    check(bright_lacks < 0.01, "a bright room lacks light");
    // The lamp goes out, and comes on.
    // (What it lacks then goes by what the walls still give by the probes: the lamp's own light is out of it.)
    lit_by(0, FF7RT_LAMP_MARKED);
    run(scenes.thin, 40);
    const auto [soon, soon_off] = judge(0);
    run(scenes.thin, 120);
    const double gone = judge(0).first;
    lit_by(kBrightLamp, FF7RT_LAMP_MARKED);
    run(scenes.thin, 40);
    const double back = judge(kBrightLamp).first;
    std::printf("  40 updates after the lamp goes out %.3f (%.3f off), after 160 %.3f; 40 after it comes on %.3f\n",
                soon, soon_off, gone, back);
    check(soon_off < 0.05 && gone > 0.8 && back < 0.05, "a room is slow to lack what a lamp gave it");
    // The same by a cut, in its first frame.
    const float low[3] = {-1600, -1600, -1600}, high[3] = {1600, 1600, 1600};
    double cut[2];
    for (const bool on : {false, true}) {
      const uint32_t shot = static_cast<uint32_t>(probes::NextShot());
      lit_by(on ? kBrightLamp : 0, FF7RT_LAMP_MARKED | FF7RT_LAMP_CUT | shot << FF7RT_LAMP_SHOT_SHIFT);
      probes::NewShot(low, high);
      in.frame = ++frame;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        probes::RecordBegin(list);
        probes::RecordUpdateAtOnce(list, in, camera, frame, settings, lamps, lamp_count);
        probes::RecordEnd(list);
      });
      cut[on] = judge(on ? kBrightLamp : 0).first;
    }
    std::printf("  in the first frame of a shot without the lamp %.3f, of one with it %.3f\n", cut[0], cut[1]);
    check(cut[0] > 0.9 && cut[1] < 0.05, "a cut's first frame has the last shot's room");
    lamps = 0, lamp_count = kNone;
  }
  probes::Shutdown();
}

}  // namespace ff7rt::test
