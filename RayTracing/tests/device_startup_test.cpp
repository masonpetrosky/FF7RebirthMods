// SPDX-License-Identifier: MIT
#include "device_startup.hpp"

#include <cstdio>
#include <cstdlib>
#include <future>

int main() {
  ff7rt::addon::DeviceStartup<int> startup;
  int device = 0, other = 0;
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
