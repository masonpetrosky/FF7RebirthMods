// One patch thread across devices. The first present starts a quiet period for the game's shader cache.
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace vegfix {

template <class Job>
class PatchWorker {
 public:
  using Clock = std::chrono::steady_clock;
  using Device = decltype(Job::dev);
  using Process = void (*)(Job&);

  explicit PatchWorker(Process process, Clock::duration delay = std::chrono::seconds(5))
      : process_(process), delay_(delay) {}
  ~PatchWorker() { Stop(); }

  // For DLL teardown after device callbacks have ceased. Never wait under the loader lock.
  bool Joinable() const { return thread_.joinable(); }

  // Device callbacks serialize Start, Forget and Stop. Never join with the queue locked.
  void Start() {
    std::lock_guard lock(mutex_);
    if (thread_.joinable()) return;
    stopping_ = false;
    ready_ = Clock::time_point::max();
    thread_ = std::thread([this] { Run(); });
  }

  void FirstPresent() {
    std::lock_guard lock(mutex_);
    if (ready_ != Clock::time_point::max()) return;
    ready_ = Clock::now() + delay_;
    changed_.notify_all();
  }

  void Push(Job job) {
    std::lock_guard lock(mutex_);
    if (stopping_ || job.dev == retiring_) return;
    jobs_.push_back(std::move(job));
    changed_.notify_all();
  }

  size_t Pending() const {
    std::lock_guard lock(mutex_);
    return jobs_.size();
  }

  void Forget(Device dev) {
    std::unique_lock lock(mutex_);
    // A job in flight can requeue itself on an options change. Reject retries while draining.
    retiring_ = dev;
    const auto belongs = [dev](const Job& job) { return job.dev == dev; };
    std::erase_if(jobs_, belongs);
    changed_.wait(lock, [&] { return current_ != dev; });
    retiring_ = nullptr;
  }

  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      jobs_.clear();
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  void Run() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [&] { return stopping_ || ready_ != Clock::time_point::max(); });
    if (stopping_ || changed_.wait_until(lock, ready_, [&] { return stopping_; })) return;
    for (;;) {
      changed_.wait(lock, [&] { return stopping_ || !jobs_.empty(); });
      if (stopping_) return;
      {
        Job job = std::move(jobs_.front());
        jobs_.pop_front();
        current_ = job.dev;
        lock.unlock();
        process_(job);
      }  // Release recipe references before Forget can return.
      lock.lock();
      current_ = nullptr;
      changed_.notify_all();
    }
  }

  Process process_;
  const Clock::duration delay_;
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::thread thread_;
  std::deque<Job> jobs_;
  Device retiring_ = nullptr;
  Device current_ = nullptr;
  Clock::time_point ready_ = Clock::time_point::max();
  bool stopping_ = false;
};

}  // namespace vegfix
