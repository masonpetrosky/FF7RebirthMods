// SPDX-License-Identifier: MIT
#include "addon/device_startup.hpp"

#include <cstdio>
#include <cstdlib>
#include <future>

#include "addon/lighting_activity.hpp"
#include "addon/pass_history.hpp"
#include "capture/scene_memory.hpp"

int main() {
  using ff7rt::capture::ResolveSceneMemory;
  constexpr ff7rt::capture::SceneMemory automatic{0, 0};
  for (auto card : {15922, 8188, 15922}) {
    const auto budget = ResolveSceneMemory(card, automatic);
    const bool small = card == 8188;
    if (budget.soup_mb != (small ? 256u : 512u) || budget.blas_mb != (small ? 384u : 768u)) return 41;
    const auto custom = ResolveSceneMemory(card, {321, 1});
    if (custom.soup_mb != 321 || custom.blas_mb != 16) return 42;
  }
  static_assert(ResolveSceneMemory(0, automatic).blas_mb == 768);
  static_assert(ResolveSceneMemory(8188, {0, 512}).soup_mb == 256);
  ff7rt::addon::DeviceStartup<int> startup;
  int device = 0, other = 0;
  using namespace ff7rt::addon;
  ProbeHealthHistory<uint32_t, 2> health{{42, 43}, 2, 1, 20, 8, 75, 32, 3.5, 4.5};
  health.Reset();
  if (health.before[0] || health.before[1] || health.before_count || health.before_next || health.after ||
      health.runs || health.lines || health.learnt || health.usual != 0 || health.usual_ours != 0)
    return 43;
  CascadeHistory cascades;
  const auto initial = cascades.Take();
  cascades.Observe({5000, 0.5f});
  cascades.Observe({4000, 0.25f});
  cascades.Observe({6000, 0});
  cascades.Observe({1e6f, 1});
  const auto observed = cascades.Take();
  if (observed.from != 5000 || observed.by != 0.5f || cascades.Take().from != observed.from) return 28;
  cascades.Observe({2000, 1});
  if (cascades.Take().from != 2000) return 29;
  cascades.Observe({3000, 1});
  cascades.Reset();
  const auto reset = cascades.Take();
  if (reset.from != initial.from || reset.by != initial.by) return 30;
  GuideDemand guide;
  if (guide.NextDraw()) return 20;
  guide.Request();
  if (!guide.NextDraw()) return 21;
  guide.Request();
  std::future<unsigned> workers[4];
  for (auto& worker : workers)
    worker = std::async(std::launch::async, [&] {
      unsigned wins = 0;
      for (int i = 0; i < 8; ++i) wins += guide.NextDraw();
      return wins;
    });
  unsigned wins = 0;
  for (auto& worker : workers) wins += worker.get();
  if (wins != 8 || guide.NextDraw()) return 22;
  guide.Request();
  guide.Reset();
  if (guide.NextDraw() || guide.Draws() != 36) return 23;
  SceneInputs<int> inputs;
  if (inputs.Read(1, 8)) return 24;
  inputs.Publish(23, 3);
  if (inputs.Read(11, 8) != 23 || inputs.Read(12, 8)) return 25;
  inputs.Reset();
  if (inputs.Read(3, 8)) return 26;
  inputs.Publish(42, 1);
  if (inputs.Read(1, 8) != 42) return 27;
  LightingActivity activity;
  const auto illuminate = [&](int*) {
    SunLight sun;
    sun.seen = true;
    activity.RecordSun(sun);
    for (unsigned i = 0; i < static_cast<unsigned>(LightingPass::Count); ++i)
      activity.Mark(static_cast<LightingPass>(i), 50);
  };
  if (!startup.Attach(&device) || !startup.Begin(illuminate, false)) return 8;
  if (!activity.Sun().seen || !activity.Rendered(50) || !activity.Recent(LightingPass::Ao, 58) ||
      activity.Recent(LightingPass::Ao, 59))
    return 9;
  startup.Stop(&device, [&](bool) { activity.Reset(); });
  if (!startup.Attach(&other) || !startup.Begin([](int*) {}, false)) return 10;
  if (activity.Rendered(50) || activity.Sun().seen) return 11;
  for (unsigned i = 0; i < static_cast<unsigned>(LightingPass::Count); ++i)
    if (activity.Recent(static_cast<LightingPass>(i), 51)) return 12;
  activity.Mark(LightingPass::LevelShadow, 51);
  if (activity.Rendered(51)) return 13;
  startup.Stop(&other, [&](bool) { activity.Reset(); });
  auto stop = [&](int* d) {
    bool started = false;
    startup.Stop(d, [&](bool ran) {
      started = ran;
      if (startup.Attach(&other)) std::abort();
    });
    return started;
  };
  auto init = [](int* d) { ++*d; };
  if (startup.Begin(init) || !startup.Attach(&device) || startup.Attach(&other)) return 1;
  if (stop(&device) || startup.Begin(init)) return 2;
  if (!startup.Attach(&device) || !startup.Begin(init, false) || !startup.Ready()) return 3;
  if (stop(&other) || startup.Begin(init) || !stop(&device) || device != 1) return 4;
  for (int i = 0; i < 100; ++i) {
    if (!startup.Attach(&device) || !startup.Begin(init) || startup.Begin(init)) return 5;
    if (!stop(&device) || startup.Ready() || device != i + 2) return 6;
  }
  std::promise<void> release;
  auto gate = release.get_future();
  startup.Attach(&other);
  startup.Begin([&](int* d) {
    gate.wait();
    ++*d;
  });
  const bool starting = startup.Starting() && !startup.Ready();
  auto stopped = std::async(std::launch::async, [&] { return stop(&other); });
  const auto status = stopped.wait_for(std::chrono::milliseconds(20));
  release.set_value();
  if (!stopped.get() || status != std::future_status::timeout || other != 1) return 7;
  if (!starting || startup.Starting() || startup.Ready()) return 44;
  puts("Device startup lifetime checks passed");
}
