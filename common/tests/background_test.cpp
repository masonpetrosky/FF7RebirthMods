// BackgroundQueue (common/background.hpp) on its own: what our parts' log lines rely on. A job runs in the caller
// while no thread runs and on the queue's thread while one does, in the order posted, without the caller waiting for
// a slow one; Flush and Stop return with everything done; Start and Stop are counted (a device each); after Abandon
// (the process's end) jobs run in the caller again and no lock is needed. The alarm rings once, in its time, between
// jobs; a new one takes the old one's place, and neither CancelAlarm nor Stop leaves it to ring.
// SPDX-License-Identifier: MIT
#include "common/background.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#include "common/runtime_watch.hpp"

int main() {
  using Clock = std::chrono::steady_clock;
  using std::chrono::milliseconds;
  int failures = 0;
  const auto check = [&](bool ok, const char* what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    failures += ok ? 0 : 1;
  };
  const auto ms_since = [](Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
  };
  const std::thread::id here = std::this_thread::get_id();

  {
    ff7r::RuntimeWatch watch;
    const auto now = Clock::now();
    const auto later = now + std::chrono::seconds(31);
    watch.Attach(now);
    check(!watch.Detach(now) && !watch.Armed(), "startup teardown cannot arm exit");
    watch.Attach(now);
    watch.Attach(now);
    check(!watch.Detach(later), "a second swap chain still exists");
    const auto original = watch.Detach(later);
    check(watch.Current(original), "last long-running runtime arms exit");
    int ends = 0;
    bool visible = false;
    auto finish = [&](uint64_t ticket) { watch.Finish(ticket, [&] { return visible; }, [&] { ++ends; }); };
    watch.Attach(later);
    finish(original);
    const auto next = watch.Detach(later);
    finish(original);
    visible = true;
    finish(next);
    check(ends == 0, "restored runtime, later teardown and restored window cancel queued exit");
    visible = false;
    watch.Finish(
        next,
        [&] {
          watch.Attach(later);
          return false;
        },
        [&] { ++ends; });
    check(ends == 0, "runtime restored during window enumeration cancels exit");
    finish(watch.Detach(later));
    check(ends == 1, "only the current closed runtime can finish");
  }

  {
    // Hold the last device's worker inside a job until the next device attempts to start.
    ff7r::BackgroundQueue q;
    std::promise<void> entered, resume, starting;
    auto gate = resume.get_future();
    q.Start();
    q.Post([&] {
      entered.set_value();
      gate.wait();
    });
    entered.get_future().wait();
    std::atomic<int> saved{0};
    q.Save(L"quality", [&] { saved = 1; });
    auto stop = std::async(std::launch::async, [&] { q.Stop(); });
    const auto deadline = Clock::now() + milliseconds(3000);
    std::atomic<bool> inline_job{false};
    while (!inline_job && Clock::now() < deadline) {
      q.Post([&] { inline_job = std::this_thread::get_id() == here; });
      std::this_thread::yield();
    }
    check(inline_job, "last Stop switched to synchronous posting");
    q.Save(L"quality", [&] { saved = 2; });
    auto flush = std::async(std::launch::async, [&] { q.Flush(); });
    check(flush.wait_for(milliseconds(100)) == std::future_status::timeout, "Flush waits during the final drain");
    auto restart = std::async(std::launch::async, [&] {
      starting.set_value();
      q.Start();
    });
    starting.get_future().wait();
    const bool waited = restart.wait_for(milliseconds(100)) == std::future_status::timeout;
    resume.set_value();
    if (flush.wait_for(milliseconds(3000)) != std::future_status::ready ||
        stop.wait_for(milliseconds(3000)) != std::future_status::ready ||
        restart.wait_for(milliseconds(3000)) != std::future_status::ready) {
      fprintf(stderr, "FAIL  overlapping Stop and Start hung\n");
      std::_Exit(1);
    }
    stop.get();
    check(saved == 2, "a save during shutdown supersedes the queued value");
    restart.get();
    check(waited, "new worker waits for the old worker to exit");
    std::thread::id ran;
    q.Post([&] { ran = std::this_thread::get_id(); });
    q.Stop();
    check(ran != here && ran != std::thread::id{}, "restarted worker handles jobs");
  }

  {
    ff7r::BackgroundQueue q;
    std::promise<void> entered, resume;
    auto gate = resume.get_future();
    int writes = 0, value = 0;
    q.Start();
    q.Post([&] {
      entered.set_value();
      gate.wait();
    });
    entered.get_future().wait();
    for (int i = 0; i < 65537; ++i) q.Post([] {});
    q.Save(L"option", [&] { value = 1; });
    q.Save(L"option", [&] {
      value = 2;
      ++writes;
    });
    q.Save(L"other", [&] { ++writes; });
    resume.set_value();
    q.Flush();
    check(q.dropped() == 1 && value == 2 && writes == 2, "settings coalesce and survive a full log queue");
    q.Save(L"option", [&] { value = 3; });
    q.Stop();
    check(value == 3, "a later batch can save the same setting");
  }

  {
    ff7r::BackgroundQueue q;
    std::thread::id ran;
    q.Post([&] { ran = std::this_thread::get_id(); });
    check(ran == here, "without a thread a job runs in the caller, before Post returns");
    q.Flush();  // nothing to wait for
    q.Stop();   // nothing to stop
  }

  {
    ff7r::BackgroundQueue q;
    q.Start();
    std::mutex m;
    std::vector<int> order;
    std::thread::id ran;
    const Clock::time_point start = Clock::now();
    q.Post([&] {
      std::this_thread::sleep_for(milliseconds(100));
      std::lock_guard lock(m);
      order.push_back(0);
      ran = std::this_thread::get_id();
    });
    for (int i = 1; i <= 200; ++i)
      q.Post([&, i] {
        std::lock_guard lock(m);
        order.push_back(i);
      });
    const double posted = ms_since(start);
    q.Flush();
    const double flushed = ms_since(start);
    bool in_order = order.size() == 201;
    for (size_t i = 0; in_order && i < order.size(); ++i) in_order = order[i] == static_cast<int>(i);
    printf("      201 jobs posted in %.2f ms while the first takes 100 ms; all done after %.1f ms\n", posted, flushed);
    check(posted < 50, "the caller does not wait for a slow job");
    check(flushed >= 95, "Flush returns once every job is done");
    check(in_order, "jobs run in the order posted");
    check(ran != here && ran != std::thread::id(), "on the queue's thread");

    q.Start();  // a second device
    q.Stop();   // gone again: the first one's thread stays
    std::thread::id second;
    q.Post([&] { second = std::this_thread::get_id(); });
    q.Flush();
    check(second == ran, "Start and Stop are counted: one device's Stop of two leaves the thread");

    std::atomic<int> done{0};
    for (int i = 0; i < 50; ++i)
      q.Post([&] {
        std::this_thread::sleep_for(milliseconds(1));
        ++done;
      });
    q.Stop();
    check(done.load() == 50, "Stop returns with every job done");
    std::thread::id after;
    q.Post([&] { after = std::this_thread::get_id(); });
    check(after == here, "after Stop a job runs in the caller");

    q.Start();
    std::thread::id again;
    q.Post([&] { again = std::this_thread::get_id(); });
    q.Flush();
    check(again != here && again != std::thread::id(), "started again, a job runs on a thread again");
  }  // (the destructor stops it)

  {
    ff7r::BackgroundQueue q;
    q.Start();
    std::mutex m;
    std::vector<int> seen;
    std::vector<std::thread> posters;
    for (int t = 0; t < 4; ++t)
      posters.emplace_back([&, t] {
        for (int i = 0; i < 500; ++i)
          q.Post([&, t, i] {
            std::lock_guard lock(m);
            seen.push_back(t * 1000 + i);
          });
      });
    for (std::thread& p : posters) p.join();
    q.Stop();
    int last[4] = {-1, -1, -1, -1};
    bool each_in_order = seen.size() == 2000;
    for (const int v : seen) {
      each_in_order = each_in_order && v % 1000 == last[v / 1000] + 1;
      last[v / 1000] = v % 1000;
    }
    check(each_in_order, "four threads' 2000 jobs all run, each thread's in its own order");
    check(q.dropped() == 0, "none dropped");
  }

  {
    ff7r::BackgroundQueue q;
    std::atomic<int> rang{0};
    std::atomic<double> at{0};
    q.SetAlarm(milliseconds(1), [&] { rang += 100; });
    std::this_thread::sleep_for(milliseconds(30));
    check(rang == 0, "without a thread the alarm does not ring");
    q.CancelAlarm();
    q.Start();
    Clock::time_point start = Clock::now();
    std::thread::id ran;
    q.SetAlarm(milliseconds(40), [&] { rang += 100; });
    q.SetAlarm(milliseconds(120), [&] {
      at = ms_since(start);
      ran = std::this_thread::get_id();
      ++rang;
    });
    std::atomic<int> jobs{0};
    for (int i = 0; i < 20; ++i) {
      q.Post([&] { ++jobs; });
      q.Flush();
    }
    const int early = rang.load();
    check(jobs == 20 && (early == 0 || ms_since(start) >= 120), "jobs run while an alarm is set, and it waits");
    std::this_thread::sleep_for(milliseconds(250));
    q.Flush();
    printf("      the alarm set for 120 ms rang after %.1f ms\n", at.load());
    check(rang == 1 && at >= 119 && ran != here, "the second alarm alone rings, once, on the queue's thread");
    q.SetAlarm(milliseconds(30), [&] { rang += 100; });
    q.CancelAlarm();
    std::this_thread::sleep_for(milliseconds(60));
    check(rang == 1, "a cancelled alarm does not ring");
    q.SetAlarm(std::chrono::hours(1), [&] { rang += 100; });
    start = Clock::now();
    q.Stop();
    const double stopped = ms_since(start);
    q.Start();
    std::this_thread::sleep_for(milliseconds(20));
    check(rang == 1 && stopped < 1000, "Stop does not wait for an alarm, and the next thread knows nothing of it");
  }

  {
    ff7r::BackgroundQueue q;
    q.Start();
    int batches = 0, alarm_batch = -1;
    ff7r::BackgroundQueue::Job post_again = [&] {
      if (++batches == 1) q.SetAlarm(milliseconds(0), [&] { alarm_batch = batches; });
      if (batches < 100) q.Post(post_again);
    };
    q.Post(post_again);
    q.Flush();
    check(batches == 100 && alarm_batch == 1, "a due alarm runs before the next continuously replenished batch");
  }

  {
    // The process's end as the add-on meets it: the queue is never destroyed (its thread here still waits).
    auto* q = new ff7r::BackgroundQueue;
    q->Start();
    q->Abandon();
    std::thread::id ran;
    q->Post([&] { ran = std::this_thread::get_id(); });
    check(ran == here, "after Abandon a job runs in the caller");
  }

  printf(failures == 0 ? "background_test: all passed\n" : "background_test: %d FAILED\n", failures);
  return failures == 0 ? 0 : 1;
}
