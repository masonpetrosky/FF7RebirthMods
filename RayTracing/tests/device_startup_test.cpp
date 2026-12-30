// SPDX-License-Identifier: MIT
#include "device_startup.hpp"

#include <cstdio>
#include <cstdlib>
#include <future>

#include "lighting_activity.hpp"
#include "pass_history.hpp"

int main() {
  ff7rt::addon::DeviceStartup<int> startup;
  int device = 0, other = 0;
  using namespace ff7rt::addon;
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
  auto stopped = std::async(std::launch::async, [&] { return stop(&other); });
  const auto status = stopped.wait_for(std::chrono::milliseconds(20));
  release.set_value();
  if (!stopped.get() || status != std::future_status::timeout || other != 1) return 7;
  puts("Device startup lifetime checks passed");
}
