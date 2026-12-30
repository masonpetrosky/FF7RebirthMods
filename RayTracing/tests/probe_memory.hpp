// How long the probes keep a light that is gone (probes.hlsl, Blend: each texel's memory), on a closed room with a
// window as the only light: few of a probe's rays find it, the noise in which a change is hardest to tell. The room
// comes with a wide window and with most of it walled up, as a cave whose walls the game draws only once the camera
// looks their way. And the sun that comes on in the
// dark, as after a load.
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

#include "geometry/scene_fit.hpp"
#include "gpu.hpp"
#include "indirect/probes.hpp"
#include "lamps/lamp_marks.h"
#include "lamps/lamps.hpp"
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
    sky.Attach(UploadSky(gpu, SkyWords(nits)));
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
        stands.push_back({x * 100.0, y * 100.0, z * 100.0});
      }
  constexpr uint32_t kTexels = probes::kIrradianceInside * probes::kIrradianceInside;
  const auto light = [&](bool lamps_alone = false) {  // (or how much of it is not the day's)
    const auto maps =
        gpu.Read(probes::IrradianceBuffer(), size_t{probes::kProbesPerCascade} * probes::kIrradianceBytes);
    std::vector<float> values;
    values.reserve(room.size() * kTexels);
    for (const uint32_t p : room)
      for (uint32_t t = 0; t < kTexels; ++t) {
        const uint32_t texel =
            (t / probes::kIrradianceInside + 1) * probes::kIrradianceSide + t % probes::kIrradianceInside + 1;
        uint16_t halves[4];  // (probes_common.hlsli: green, and in the last one's upper byte the share, FreeShare)
        std::memcpy(halves, maps.data() + size_t{p} * probes::kIrradianceBytes + texel * 8, 8);
        const float green = HalfToFloat(halves[1]);
        const int code = halves[3] >> 8;
        const float odds = std::exp2(static_cast<float>(code) * (26.0f / 255) - 16);
        const float share = code == 0 ? 0 : code == 255 ? 1 : odds / (1 + odds);
        values.push_back(lamps_alone ? green * share : green);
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
  // The sun that comes on in the dark, as after a load: the probes come up to its light at once and never beyond it.
  {
    const BareInputs dusk(gpu, view, 1);
    in.sky_level = dusk.in.sky_level;
    const float to_sun[3] = {0.8f, 0.36f, 0.48f};
    std::memcpy(in.to_sun, to_sun, sizeof(to_sun));
    probes::LightChanged();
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
  // How much of the light is the day's (probes.hlsl, Blend: a texel keeps what is not): all of it by a sky alone, and
  // none of what a lamp in the middle of the room brings.
  {
    const float no_lux[3] = {};
    std::memcpy(in.sun_color, no_lux, sizeof(no_lux));
    in.sky_level = bare.sky->GetGPUVirtualAddress();
    lamps::GameUniforms uniforms = {};
    uniforms.inv_radius = 1.0f / 1600;
    for (float& c : uniforms.color) c = 2e8f;
    uniforms.source_radius = 10;
    uniforms.spot_angles[0] = -2;
    lamps::Lamp lamp = {};
    check(lamps::FromUniforms(uniforms, &lamp), "the lamp in the room");
    double all[2], rest[2];
    for (const bool lit : {false, true}) {
      if (lit) lamps = probes::UploadLamps(&lamp, 1), lamp_count = 1;
      probes::LightChanged();
      run(scenes.wide, 250);
      all[lit] = mean(light()), rest[lit] = mean(light(true));
    }
    std::printf("The day's light: %.4g nits, %.3g of it not the day's; with a lamp %.4g and %.4g\n", all[0], rest[0],
                all[1], rest[1]);
    check(rest[0] < 1e-3 * all[0], "the sky's light is not all the day's");
    check(rest[1] > 1 && std::abs(rest[1] / (all[1] - all[0]) - 1) < 0.1, "a lamp's light is taken for the day's");
  }
  probes::Shutdown();
}

}  // namespace ff7rt::test
