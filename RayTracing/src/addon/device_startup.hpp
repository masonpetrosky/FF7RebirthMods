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

  bool Ready() const { return state_.load(std::memory_order_acquire) == State::Ready; }
  bool Starting() const { return state_.load(std::memory_order_acquire) == State::Starting; }

  template <class Start>
  bool Begin(Start start, bool asynchronous = true) {
    std::lock_guard lock(mutex_);
    if (!device_ || worker_.joinable() || Ready()) return false;
    auto run = [this, device = device_, start = std::move(start)] {
      start(device);
      state_.store(State::Ready, std::memory_order_release);
    };
    state_ = State::Starting;
    if (asynchronous) {
      try {
        worker_ = std::thread(run);
      } catch (const std::system_error&) {
        state_ = State::Idle;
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
    const bool started = state_.exchange(State::Idle) == State::Ready;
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
  enum class State { Idle, Starting, Ready };
  std::atomic<State> state_{State::Idle};
};

}  // namespace ff7rt::addon
