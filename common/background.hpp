// What must not hold up the game's threads, done by a thread of the add-on's own, in the order it was posted: our
// parts' log lines (common/part.hpp, Part::Log) and their writes to the settings file while the game runs.
// Why: ReShade writes each log line through to the disk before its call returns (its log is opened so that a crash
// loses no line), and a settings write rewrites the file. On an idle disk that is 0.1 ms a line, and nobody saw it;
// while the game streams what comes into view it is 5 to 15 ms a line, which is exactly when our parts log (a lamp or
// a group of meshes seen for the first time). Measured 2026-12-09 for the player's "frame time spikes when running
// around": the ray tracing's SampleGI callback took 10 to 30 ms in the frames that logged 2 to 13 new lamps, all of
// it inside the log's calls, and the sky's level saved to the ini took 6 ms of a present.
// The thread runs while a device lives (Start at its init, Stop at its destruction, counted: ReShade unloads its
// add-ons right after the last device's destruction, and a thread must be gone before its code is). Without it a job
// runs in the caller, as before: the lines of an add-on's load and unload.
// It also keeps one alarm: a job for later, for what must be looked at again after a while (common/addon.hpp's
// stuck_exit).
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

namespace ff7r {

class BackgroundQueue {
 public:
  using Job = std::function<void()>;
  using Clock = std::chrono::steady_clock;

  BackgroundQueue() = default;
  BackgroundQueue(const BackgroundQueue&) = delete;
  BackgroundQueue& operator=(const BackgroundQueue&) = delete;
  // (A queue of the add-on's whole life is never destroyed: Background() below.)
  ~BackgroundQueue() {
    {
      std::lock_guard lock(mutex_);
      devices_ = devices_ != 0 ? 1 : 0;
    }
    Stop();
  }

  // `job` runs on the queue's thread after every job posted before it; in the caller, now, while no thread runs.
  // Past kMost jobs waiting (a disk that has stopped answering) a job is dropped and counted.
  void Post(Job job) {
    if (running_.load(std::memory_order_acquire)) {
      std::unique_lock lock(mutex_);
      if (!stopping_) {
        if (jobs_.size() < kMost) jobs_.push_back(std::move(job));
        else ++dropped_;
        lock.unlock();
        wake_.notify_one();
        return;
      }
    }
    job();
  }

  // Settings have a finite set of keys and must survive diagnostic overflow.
  // deque push_back preserves references. Forget them when a batch leaves the lock.
  void Save(std::wstring key, Job job) {
    if (running_.load(std::memory_order_acquire)) {
      std::unique_lock lock(mutex_);
      // Keep joining the drain until the worker closes it under this lock.
      // An inline write could otherwise overtake an older batch of settings.
      if (running_.load(std::memory_order_relaxed)) {
        auto& slot = pending_[std::move(key)];
        if (slot) {
          *slot = std::move(job);
        } else {
          jobs_.push_back(std::move(job));
          slot = &jobs_.back();
        }
        lock.unlock();
        wake_.notify_one();
        return;
      }
    }
    job();
  }

  // `job` runs on the queue's thread once `wait` has passed, unless CancelAlarm or Stop comes first. There is one
  // alarm: a second call replaces the first. Without a thread it never rings.
  void SetAlarm(Clock::duration wait, Job job) {
    {
      std::lock_guard lock(mutex_);
      alarm_ = std::move(job);
      alarm_at_ = Clock::now() + wait;
    }
    wake_.notify_one();
  }
  void CancelAlarm() {
    std::lock_guard lock(mutex_);
    alarm_ = nullptr;
  }

  // A device lives: the thread runs from the first one's Start to the last one's Stop.
  void Start() {
    std::lock_guard lifecycle(lifecycle_);
    std::lock_guard lock(mutex_);
    if (devices_++ != 0) return;
    stopping_ = false;
    try {
      thread_ = std::thread([this] { Run(); });
    } catch (const std::system_error&) {
      return;  // no thread to be had: jobs go on running in the caller
    }
    running_.store(true, std::memory_order_release);
  }

  // The last device's: every job posted is done and the thread has ended when it returns. Not under the loader's
  // lock (a thread cannot end while another holds it).
  void Stop() {
    std::lock_guard lifecycle(lifecycle_);
    std::thread thread;
    {
      std::lock_guard lock(mutex_);
      if (devices_ == 0 || --devices_ != 0) return;
      stopping_ = true;  // New posts now run inline. Flush still sees the outgoing worker.
      alarm_ = nullptr;
      thread = std::move(thread_);
    }
    wake_.notify_all();
    if (thread.joinable()) thread.join();
  }

  // Every queued job has finished when it returns (a crash report's lines, before the process may die).
  // Not from a job.
  void Flush() {
    if (!running_.load(std::memory_order_acquire)) return;
    std::unique_lock lock(mutex_);
    idle_.wait(lock, [&] { return jobs_.empty() && !busy_; });
  }

  // At the process's end: Windows has ended the thread already, wherever it was, and nothing ran Stop (the game
  // exits without destroying its device). From here on jobs run in the caller. No lock is taken, as the thread may
  // have been ended holding it, and the std::thread is let go: reaching its destructor attached is std::terminate.
  void Abandon() {
    running_.store(false, std::memory_order_release);
    if (thread_.joinable()) thread_.detach();
  }

  uint64_t dropped() {
    std::lock_guard lock(mutex_);
    return dropped_;
  }

 private:
  static constexpr size_t kMost = 1 << 16;

  void Run() {
    std::deque<Job> batch;
    for (;;) {
      {
        std::unique_lock lock(mutex_);
        busy_ = false;
        if (jobs_.empty()) idle_.notify_all();
        while (!stopping_ && jobs_.empty()) {
          if (!alarm_) {
            wake_.wait(lock);
          } else if (Clock::now() < alarm_at_) {
            wake_.wait_until(lock, alarm_at_);
          } else {
            break;
          }
        }
        // Check at every batch boundary, even under continuous diagnostic traffic.
        if (!stopping_ && alarm_ && Clock::now() >= alarm_at_) {
          jobs_.push_front(std::move(alarm_));
          alarm_ = nullptr;
        }
        if (jobs_.empty()) {
          running_.store(false, std::memory_order_release);
          return;
        }
        pending_.clear();
        batch.swap(jobs_);
        busy_ = true;
      }
      for (Job& job : batch) job();
      batch.clear();
    }
  }

  // Only device transitions take this lock, including the join. The outgoing worker
  // must still be able to take mutex_ and observe stopping_ before Start resets it.
  std::mutex lifecycle_;
  std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::deque<Job> jobs_;
  std::map<std::wstring, Job*> pending_;
  Job alarm_;
  Clock::time_point alarm_at_{};
  std::thread thread_;
  std::atomic<bool> running_{false};  // worker exists, including its final drain
  bool stopping_ = false, busy_ = false;
  int devices_ = 0;
  uint64_t dropped_ = 0;
};

// The add-on file's one queue. Never destroyed: at the process's end its thread is gone and its lock may be held.
inline BackgroundQueue& Background() {
  static BackgroundQueue* const queue = new BackgroundQueue;
  return *queue;
}

}  // namespace ff7r
