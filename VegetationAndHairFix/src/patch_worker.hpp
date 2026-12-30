// One patch thread across devices. The first present starts a quiet period for the game's shader cache.
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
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

  // Chapter 12 startup measured 52 jobs and 1.6 MiB, counting shared blobs per recipe.
  static constexpr size_t kMaxJobs = 512, kMaxBytes = 16 * 1024 * 1024;
  struct Stats {
    size_t bytes = 0, peak_bytes = 0, peak_jobs = 0, coalesced = 0, rejected = 0, cancelled = 0;
  };

  Stats Snapshot() const {
    std::lock_guard lock(mutex_);
    return stats_;
  }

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
    stats_ = {};
    ready_ = Clock::time_point::max();
    thread_ = std::thread([this] { Run(); });
  }

  void FirstPresent() {
    std::lock_guard lock(mutex_);
    if (ready_ != Clock::time_point::max()) return;
    ready_ = Clock::now() + delay_;
    changed_.notify_all();
  }

  // A job reads current options when processed. A second request for the same
  // pipeline incarnation therefore needs no second queued copy.
  // For settings rebuilds, remember one refill callback for the whole source map.
  // Rejected jobs retain no payload here. Never retry a job that cannot fit alone.
  bool Push(Job job, void (*refill)() = nullptr) {
    std::lock_guard lock(mutex_);
    if (stopping_ || job.dev == retiring_) return true;
    if (job.serial && std::any_of(jobs_.begin(), jobs_.end(), [&](const Job& pending) {
          return pending.serial == job.serial && pending.dev == job.dev;
        })) {
      ++stats_.coalesced;
      return true;
    }
    if (jobs_.size() >= kMaxJobs || job.bytes > kMaxBytes - stats_.bytes) {
      if (refill && job.bytes <= kMaxBytes) refill_ = refill;
      ++stats_.rejected;
      return false;
    }
    jobs_.push_back(std::move(job));
    stats_.bytes += jobs_.back().bytes;
    stats_.peak_jobs = std::max(stats_.peak_jobs, jobs_.size());
    stats_.peak_bytes = std::max(stats_.peak_bytes, stats_.bytes);
    changed_.notify_all();
    return true;
  }

  void Cancel(Device dev, uint64_t serial) {
    std::lock_guard lock(mutex_);
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
      if (it->serial != serial || it->dev != dev) continue;
      stats_.bytes -= it->bytes;
      jobs_.erase(it);
      ++stats_.cancelled;
      changed_.notify_all();
      break;
    }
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
    stats_.bytes = 0;
    for (const auto& job : jobs_) stats_.bytes += job.bytes;
    changed_.notify_all();
    changed_.wait(lock, [&] { return current_ != dev; });
    retiring_ = nullptr;
  }

  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      jobs_.clear();
      refill_ = nullptr;
      stats_.bytes = 0;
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
      changed_.wait(lock, [&] { return stopping_ || !jobs_.empty() || refill_; });
      if (stopping_) return;
      if (jobs_.empty()) {
        // The callback takes the pipeline lock and may call Push again.
        const auto refill = std::exchange(refill_, nullptr);
        lock.unlock();
        refill();
        lock.lock();
        continue;
      }
      {
        Job job = std::move(jobs_.front());
        jobs_.pop_front();
        stats_.bytes -= job.bytes;
        current_ = job.dev;
        lock.unlock();
        process_(job);
      }  // Release recipe references before Forget can return.
      lock.lock();
      current_ = nullptr;
      changed_.notify_all();
    }
  }

  Stats stats_;
  Process process_;
  void (*refill_)() = nullptr;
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
