// The lamps of a cutscene's shot, in a closed room that has no other light: the next shot's view comes without them,
// and the one after with them. What the probes and the bounce cache hold is right in the new view's first frame, and
// stays where the cut changed nothing near. Without word of the cut the last shot's light stays for a second and more:
// a wall of Kalm's inn glowed with it (2026-12-25). SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "indirect/probes.hpp"
#include "kBounceAsk.h"
#include "lamps/lamps.hpp"
#include "probe_memory.hpp"
#include "textures.hpp"

namespace ff7rt::test {

inline void CheckShotLights(Gpu& gpu, Checks& check, ID3D12Resource* view, const MemoryScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  probes::Settings settings;
  std::string why;
  if (!probes::Initialize(gpu.device, probes::UpdatedCount(settings), settings.rays, &why)) {
    check(false, "the shots' light: " + why);
    return;
  }
  ComPtr<ID3D12PipelineState> ask;
  ask.Attach(compute::MakePipeline(gpu.device, probes::RootSignature(), kBounceAsk, sizeof(kBounceAsk),
                                   "the bounce cache asked", &why));
  constexpr uint32_t kPoints = 4096;
  ComPtr<ID3D12Resource> answers;
  answers.Attach(gpu.Uav(kPoints * 16));
  if (!ask || !answers) {
    check(false, "the shots' light: " + why);
    return;
  }
  BareInputs bare(gpu, view, 0);
  gi::LightInputs& in = bare.in;
  in.tlas = scenes.thin;
  const float camera[3] = {}, clip[16] = {}, pre[3] = {};
  lamps::GameUniforms uniforms = {};
  uniforms.inv_radius = 1.0f / 1600;
  for (float& c : uniforms.color) c = 2e7f;
  uniforms.source_radius = 40;  // (a studio light's: it goes with its shot, in view or not)
  uniforms.spot_angles[0] = -2;
  lamps::Lamp key = {};
  check(lamps::FromUniforms(uniforms, &key), "the key light of a shot");
  lamps::Lamp far_off = key;  // one that lights another place
  far_off.position[0] = 12000;
  far_off.inv_radius = 1.0f / 500;

  lamps::KeptList list;
  uint32_t frame = 0;
  bool first = true;
  struct Light {
    double front = 0, back = 0;  // the cells' mean (nits), before the origin and behind it
    double lit = 0;              // the share of the points whose cell held any
    double probes = 0;           // the nearest cascade's, the probes in the room
  };
  probes::SetBounceCache(true);
  // A frame: whether the lamp is drawn in it, whether it is a cut's first, and whether the caches are told of that.
  std::vector<lamps::Lamp> also;  // and what else is drawn
  const auto run = [&](bool lit, bool cut = false, bool told = true, bool front_alone = false) {
    if (cut) list.NewView(told ? probes::NextShot() : -1);
    std::vector<lamps::Lamp> drawn = also;
    if (lit) drawn.push_back(key);
    list.Update(drawn, clip, pre, camera, frame / 60.0, lamps::Settings{});
    const bool other = list.stats().cut != 0;
    if (other) probes::NewShot(list.stats().cut_low, list.stats().cut_high);
    const uint32_t count = static_cast<uint32_t>(list.given().size());
    const auto lamps_at = count != 0 ? probes::UploadLamps(list.given().data(), count) : 0;
    in.frame = frame;
    gpu.Run([&](ID3D12GraphicsCommandList* l) {
      probes::RecordBegin(l);
      if (other) probes::RecordUpdateAtOnce(l, in, camera, frame, settings, lamps_at, count);
      else probes::RecordUpdate(l, in, camera, frame, settings, lamps_at, count);
      probes::RecordBounceCache(l, in, std::exchange(first, false));
      auto asked = in;
      asked.samples_pitch = static_cast<uint32_t>(scenes.half) | (front_alone ? 0x80000000u : 0u);
      probes::RecordWithProbes(l, asked, ask.Get(), 0, answers->GetGPUVirtualAddress(), kPoints / 64, 1);
      compute::UavBarrier(l);
      probes::RecordEnd(l);
    });
    ++frame;
  };
  const auto look = [&] {
    Light now;
    const auto got = gpu.Read(answers.Get(), kPoints * 16);
    double n[2] = {}, sum[2] = {};
    for (uint32_t i = 0; i < kPoints; ++i) {
      float a[4];
      std::memcpy(a, got.data() + size_t{i} * 16, sizeof(a));
      const int behind = a[2] < 0;
      now.lit += a[1] / kPoints;
      sum[behind] += a[0], n[behind] += a[1];
    }
    now.front = sum[0] / std::max(n[0], 1.0), now.back = sum[1] / std::max(n[1], 1.0);
    const auto maps =
        gpu.Read(probes::IrradianceBuffer(), size_t{probes::kProbesPerCascade} * probes::kIrradianceBytes);
    const int reach = static_cast<int>(scenes.half / 100) - 1;
    double texels = 0;
    for (int z = -reach; z <= reach; ++z)
      for (int y = -reach; y <= reach; ++y)
        for (int x = -reach; x <= reach; ++x) {
          const int cell[3] = {x, y, z};
          size_t p = 0;
          for (int a = 2; a >= 0; --a)
            p = p * static_cast<size_t>(probes::kDims[a]) +
                static_cast<size_t>(((cell[a] % probes::kDims[a]) + probes::kDims[a]) % probes::kDims[a]);
          for (uint32_t t = 0; t < probes::kIrradianceInside * probes::kIrradianceInside; ++t) {
            const size_t texel =
                (t / probes::kIrradianceInside + 1) * probes::kIrradianceSide + t % probes::kIrradianceInside + 1;
            uint16_t green;
            std::memcpy(&green, maps.data() + p * probes::kIrradianceBytes + texel * 8 + 2, 2);
            now.probes += HalfToFloat(green);
            ++texels;
          }
        }
    now.probes /= std::max(texels, 1.0);
    return now;
  };
  const auto say = [&](const char* what, const Light& now, const Light& whole) {
    std::printf("%s: the cells %.3f of the lamp's light before and %.3f behind (%.0f%% held any), the probes %.3f\n",
                what, now.front / whole.front, now.back / whole.back, 100 * now.lit, now.probes / whole.probes);
  };
  for (int i = 0; i < 400; ++i) run(true);
  const Light whole = look();
  std::printf(
      "A shot's key light in a closed room: the cells %.4g nits before, %.4g behind (%.0f%% held any), the probes "
      "%.4g\n",
      whole.front, whole.back, 100 * whole.lit, whole.probes);
  check(whole.front > 1 && whole.back > 1 && whole.probes > 1 && whole.lit > 0.9, "the key light: no test");

  // The cells behind go unasked for longer than they are listed, as those of a wall that the shot leaves out of sight.
  const auto leave = [&](bool told) {
    for (int i = 0; i < 80; ++i) run(true, false, told, true);
    run(false, true, told);
    const Light at_once = look();
    for (int i = 0; i < 8; ++i) run(false);
    const Light soon = look();
    say(told ? "The next shot, its first frame" : "Without word of the cut, its first frame", at_once, whole);
    say(told ? "The next shot, eight frames on" : "Without word of the cut, eight frames on", soon, whole);
    return std::pair{at_once, soon};
  };
  const auto [kept, kept_soon] = leave(false);
  check(kept.front > 0.8 * whole.front && kept.back > 0.8 * whole.back && kept_soon.front > 0.5 * whole.front &&
            kept_soon.probes > 0.5 * whole.probes,
        "the caches forget a light by themselves: no test of a cut");
  // And back by a cut, the caches told: the light is there in the first frame.
  for (int i = 0; i < 700; ++i) run(false);
  run(true, true);
  const Light came = look();
  for (int i = 0; i < 8; ++i) run(true);
  const Light came_soon = look();
  say("A shot that brings the lamp, its first frame", came, whole);
  say("A shot that brings the lamp, eight frames on", came_soon, whole);
  check(came.front > 0.7 * whole.front && came.front < 1.3 * whole.front && came.probes > 0.6 * whole.probes &&
            came.probes < 1.4 * whole.probes && came_soon.lit > 0.5,
        "a shot's lamp is late in the caches");
  for (int i = 0; i < 400; ++i) run(true);
  const auto [gone, gone_soon] = leave(true);
  check(gone.front < 0.02 * whole.front && gone.back < 0.02 * whole.back, "the last shot's light stays in the cache");
  check(gone.probes < 0.1 * whole.probes && gone_soon.probes < 0.02 * whole.probes,
        "the last shot's light stays in the probes");
  // A cut that changes no lamp leaves the caches as they are.
  for (int i = 0; i < 700; ++i) run(true);
  run(true, true);
  const Light same = look();
  say("A cut that changes no lamp", same, whole);
  check(list.stats().cut == 0 && same.lit > 0.9 && std::abs(same.probes / whole.probes - 1) < 0.1,
        "a cut that changes no lamp empties the caches");
  // Nor does one that brings a lamp to another place: all the light held here is as it was.
  also = {far_off};
  run(true, true);
  const Light other_place = look();
  say("A cut that brings a lamp 120 m off", other_place, whole);
  check(list.stats().cut == 1 && list.stats().cut_low[0] > 10000 && other_place.lit > 0.9 &&
            std::abs(other_place.front / same.front - 1) < 0.1 && std::abs(other_place.probes / same.probes - 1) < 0.02,
        "a cut that changes a lamp far off empties the caches here");
  // The daylight is no shot's: by a window as bright as the lamp's light, a cut that takes the lamp away leaves the
  // probes what comes in there, and one that brings it adds the lamp's alone. (Begun again with the lamps', it was the
  // luck of an update's few rays that met the window: people and doors stood in patches of light for a second.)
  also.clear();
  const BareInputs outside(gpu, view, 1000);
  in.sky_level = outside.in.sky_level;
  in.tlas = scenes.wide;
  for (int i = 0; i < 1600; ++i) run(false);
  const Light by_day = look();
  for (int i = 0; i < 1600; ++i) run(true);
  const Light with_lamp = look();
  run(false, true);
  const Light left = look();
  for (int i = 0; i < 8; ++i) run(false);
  const Light left_soon = look();
  run(true, true);
  const Light lit_again = look();
  std::printf(
      "By a window: the probes %.4g nits, %.4g with the lamp; without it by a cut %.3f of the window's light, eight "
      "frames on %.3f; with it by a cut %.3f of both\n",
      by_day.probes, with_lamp.probes, left.probes / by_day.probes, left_soon.probes / by_day.probes,
      lit_again.probes / with_lamp.probes);
  check(by_day.probes > 0.3 * whole.probes && with_lamp.probes > 1.3 * by_day.probes,
        "the window and the lamp: no test");
  check(std::abs(left.probes / by_day.probes - 1) < 0.05 && std::abs(left_soon.probes / by_day.probes - 1) < 0.05,
        "the daylight in the probes does not stay through a cut");
  check(std::abs(lit_again.probes / with_lamp.probes - 1) < 0.15, "the lamp's light by a cut is off beside a window");
  probes::SetBounceCache(false);
  probes::Shutdown();
}

}  // namespace ff7rt::test
