// Exercise queue readiness and retirement without ReShade or a graphics device.
// SPDX-License-Identifier: MIT
#include "patch_worker.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>

#ifdef _WIN32
#include "recordings.hpp"
#endif

struct Job {
  int* dev;
  std::function<void()> work;
  size_t bytes = 1;
  uint64_t serial = 0;
};

int main() {
  using namespace std::chrono_literals;
  using Worker = vegfix::PatchWorker<Job>;
  auto check = [](bool passed, const char* name) {
    if (!passed) {
      std::fprintf(stderr, "FAIL: %s\n", name);
      std::_Exit(1);
    }
  };
#ifdef _WIN32
  // Recording uses D3D12 and COM. The worker queue below is portable.
  struct Object final : IUnknown {
    ULONG refs = 1, adds = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override {
      ++adds;
      return ++refs;
    }
    ULONG STDMETHODCALLTYPE Release() override { return --refs; }
  } object;
  {
    std::vector<Microsoft::WRL::ComPtr<IUnknown>> original;
    for (unsigned i = 0; i < 10000; ++i) original.emplace_back(&object);
    check(object.adds == 10000, "one reference per bind before deduplication");
  }
  object.adds = 0;
  {
    vegfix::Recording use;
    for (unsigned i = 0; i < 10000; ++i) use.Keep(&object);
    check(object.adds == 1 && use.objects.size() == 1, "one reference for ten thousand repeated binds");
  }
  check(object.refs == 1, "recording releases exactly its own references");
#endif

  auto process = [](Job& job) { job.work(); };
  int game = 0, secondary = 0;
  Worker worker(process, 50ms);
  worker.Start();
  worker.Start();
  std::promise<void> entered, resume, done;
  auto started = entered.get_future();
  auto gate = resume.get_future();
  worker.Push({&secondary, [&] { ++secondary; }});
  worker.Push({&game, [&] {
                 entered.set_value();
                 gate.wait();
                 worker.Push({&game, [&] { ++game; }});
                 ++game;
               }});
  worker.Forget(&secondary);
  check(worker.Pending() == 1 && started.wait_for(80ms) == std::future_status::timeout, "wait for first present");
  const auto before = Worker::Clock::now();
  worker.FirstPresent();
  check(started.wait_for(3s) == std::future_status::ready && Worker::Clock::now() - before >= 50ms, "startup delay");
  worker.Push({&game, [&] { ++game; }});
  auto retire = std::async(std::launch::async, [&] { worker.Forget(&game); });
  const auto deadline = Worker::Clock::now() + 3s;
  while (worker.Pending() && Worker::Clock::now() < deadline) std::this_thread::sleep_for(1ms);
  check(!worker.Pending() && retire.wait_for(0ms) == std::future_status::timeout,
        "discard queue and wait for running job");
  resume.set_value();
  check(retire.wait_for(3s) == std::future_status::ready, "retire after completion");
  worker.Push({&secondary, [&] { done.set_value(); }});
  check(done.get_future().wait_for(3s) == std::future_status::ready, "other device remains usable");
  worker.Stop();
  check(!worker.Joinable(), "normal device shutdown joins the worker");
  worker.Start();
  worker.Push({&game, [&] { ++game; }});
  worker.Stop();
  check(game == 1 && secondary == 0 && !worker.Pending(), "stop before first present discards pending work");
  Worker bounded(process);
  bounded.Start();
  check(bounded.Push({&game, [] {}, Worker::kMaxBytes, 1}), "exact byte budget");
  check(bounded.Push({&game, [] {}, 1, 1}) && bounded.Snapshot().coalesced == 1, "same pipeline queued once");
  check(!bounded.Push({&game, [] {}, 1, 2}), "byte limit");
  bounded.Cancel(&secondary, 1);
  check(bounded.Pending() == 1, "wrong device cannot cancel");
  bounded.Cancel(&game, 1);
  check(bounded.Snapshot().bytes == 0 && bounded.Snapshot().cancelled == 1, "cancel releases payload");
  for (size_t i = 0; i < Worker::kMaxJobs; ++i) check(bounded.Push({&game, [] {}}), "queue up to limit");
  check(!bounded.Push({&game, [] {}}) && bounded.Snapshot().rejected == 2, "job count limit");
  bounded.Forget(&game);
  check(bounded.Snapshot().bytes == 0 && bounded.Pending() == 0, "drain releases budget");
  bounded.Stop();
  // Fill the byte budget, then request more rebuilds than fit in one refill.
  // Neither a repeated request nor a destroyed source should retain an extra job.
  Worker retry(process, 0ms);
  static Worker* queue = &retry;
  static int applied = 0, settings = 1, remaining = 3, drains = 0;
  static std::promise<void> converged;
  static void (*refill)() = [] {
    ++drains;
    while (remaining) {
      if (!queue->Push({&applied,
                        [] {
                          applied += settings;
                          if (applied == 6) converged.set_value();
                        },
                        Worker::kMaxBytes, static_cast<uint64_t>(remaining)},
                       refill)) {
        return;
      }
      --remaining;
    }
  };
  retry.Start();
  retry.Push({&game, [] {}, Worker::kMaxBytes});
  refill();
  settings = 2;
  check(!retry.Push({&applied, [] {}, 1, 42}, refill), "repeated request while full");
  retry.Forget(&game);
  retry.FirstPresent();
  check(converged.get_future().wait_for(3s) == std::future_status::ready, "latest settings applied after saturation");
  retry.Stop();
  check(applied == 6 && drains == 4 && !remaining && !retry.Pending(), "bounded refill across multiple drains");
  retry.Start();
  retry.Push({&game, [] {}, Worker::kMaxBytes});
  check(!retry.Push({&applied, [] {}, 1, 42}, refill), "deferred at teardown");
  retry.Stop();
  retry.Start();
  retry.FirstPresent();
  std::promise<void> restarted;
  retry.Push({&game, [&] { restarted.set_value(); }});
  check(restarted.get_future().wait_for(3s) == std::future_status::ready, "restart after pending refill");
  retry.Stop();
  check(drains == 4, "shutdown drops deferred refill");
  Worker delayed(process, 1h);
  delayed.Start();
  delayed.FirstPresent();
  delayed.Push({&game, [&] { ++game; }});
  auto stopped = std::async(std::launch::async, [&] { delayed.Stop(); });
  check(stopped.wait_for(3s) == std::future_status::ready && game == 1, "stop interrupts startup delay");
  std::puts("patch_worker_test: all passed");
}
