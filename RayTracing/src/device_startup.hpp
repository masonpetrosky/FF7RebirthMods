// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

namespace ff7rt::addon {

// The renderer belongs to one device. Publish completion after the last initialization
// write. Detach the device from new requests before waiting, outside the loader lock.
template <class Device>
class DeviceStartup {
 public:
  bool Attach(Device* device) {
    std::lock_guard lock(mutex_);
    if (device_ || closing_) return false;
    device_ = device;
    return true;
  }

  bool Ready() const { return ready_.load(std::memory_order_acquire); }

  template <class Start>
  bool Begin(Start start, bool asynchronous = true) {
    std::lock_guard lock(mutex_);
    if (!device_ || worker_.joinable() || Ready()) return false;
    auto run = [this, device = device_, start = std::move(start)] {
      start(device);
      ready_.store(true, std::memory_order_release);
    };
    if (asynchronous) {
      try {
        worker_ = std::thread(run);
      } catch (const std::system_error&) {
        return false;  // retry on the next evaluation
      }
    } else {
      run();
    }
    return true;
  }

  // Ignore unrelated devices. Hold off the next Attach through resource destruction.
  template <class Cleanup>
  bool Stop(Device* device, Cleanup cleanup) {
    {
      std::lock_guard lock(mutex_);
      if (device != device_ || !device_) return false;
      device_ = nullptr;
      closing_ = true;
    }
    if (worker_.joinable()) worker_.join();
    const bool started = ready_.exchange(false);
    cleanup(started);
    std::lock_guard lock(mutex_);
    closing_ = false;
    return true;
  }

  // Process termination only. Windows already ended the worker, possibly holding mutex_.
  void Abandon() {
    if (worker_.joinable()) worker_.detach();
  }

 private:
  std::mutex mutex_;
  Device* device_ = nullptr;
  bool closing_ = false;
  std::thread worker_;
  std::atomic<bool> ready_{false};
};

}  // namespace ff7rt::addon
