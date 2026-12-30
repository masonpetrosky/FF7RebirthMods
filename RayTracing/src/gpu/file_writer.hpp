// SPDX-License-Identifier: MIT
#pragma once

#include <condition_variable>
#include <deque>
#include <thread>

#include "addon/addon_state.hpp"

namespace ff7rt::addon {

// Files written off the present thread (session 37: a check image's fwrite on it waited 19 s behind another program's
// disk writes and the game froze): the present hands a file's bytes over, this thread writes them in order and logs
// each. A stalled disk drops what does not fit in the queue rather than wait. Stopped with the device (its queue
// written), never under the loader lock.
class FileWriter {
 public:
  void Write(fs::path file, std::vector<uint8_t> bytes) {
    {
      std::lock_guard lock(mutex_);
      if (stopping_) return;
      if (queue_.size() >= kMostQueued) {
        ++dropped_;
        return;
      }
      queue_.push_back({std::move(file), std::move(bytes)});
      if (!thread_.joinable()) thread_ = std::thread([this] { Run(); });
    }
    wake_.notify_one();
  }

  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    queue_.clear();
    stopping_ = false;
  }

  // At the process's end: Windows has ended every other thread before the add-on is told, this one among them, and
  // nothing ran Stop, as the game exits without destroying its device. The std::thread must not reach its destructor
  // still attached: that is std::terminate, and every exit of a session that had written a check image was recorded
  // as the game crashing inside our add-on (0xc0000409 in abort, 2026-12-04 to 2026-12-09). No lock is taken: the
  // thread may have been ended while it held one.
  void Abandon() {
    if (thread_.joinable()) thread_.detach();
  }

  uint64_t dropped() {
    std::lock_guard lock(mutex_);
    return dropped_;
  }

 private:
  struct Job {
    fs::path file;
    std::vector<uint8_t> bytes;
  };
  static constexpr size_t kMostQueued = 8;

  void Run() {
    for (;;) {
      Job job;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;  // stopping, and everything written
        job = std::move(queue_.front());
        queue_.pop_front();
      }
      std::error_code ec;
      fs::create_directories(job.file.parent_path(), ec);
      FILE* f = nullptr;
      if (_wfopen_s(&f, job.file.c_str(), L"wb") == 0 && f != nullptr) {
        const size_t written = fwrite(job.bytes.data(), 1, job.bytes.size(), f);
        fclose(f);
        g_part.Log(written == job.bytes.size() ? reshade::log::level::info : reshade::log::level::warning,
                   std::string(job.file.extension() == L".muv"     ? "Transfer trace "
                               : job.file.extension() == L".lamps" ? "Lamps "
                                                                   : "Check image ") +
                       (written == job.bytes.size() ? "written: " : "cut short: ") + job.file.string());
      }
    }
  }

  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> queue_;
  bool stopping_ = false;
  uint64_t dropped_ = 0;
};

}  // namespace ff7rt::addon
