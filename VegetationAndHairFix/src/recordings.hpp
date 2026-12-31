// Resources used by a single D3D12 command list, including draws recorded before a settings change.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "common/gpu_markers.hpp"

namespace vegfix {

struct Recording {
  std::vector<Microsoft::WRL::ComPtr<IUnknown>> objects;
  std::vector<std::shared_ptr<void>> tables;
  D3D12_WRITEBUFFERIMMEDIATE_PARAMETER stamp{};

  std::unordered_set<IUnknown*> retained;
  void Keep(IUnknown* object) {
    if (object && retained.insert(object).second) objects.emplace_back(object);
  }

  // Called just before Close, after the last injected draw and state restoration.
  void Close(ID3D12GraphicsCommandList* commands) const {
    ff7r::gpu::MarkRecording end;
    if (SUCCEEDED(commands->QueryInterface(IID_PPV_ARGS(&end.list)))) end.stamp = stamp;
    // If the interface has gone away the slot stays occupied until device teardown.
  }
};

// One pool per device. The game submits each recording once. A list closed but
// never submitted cannot free a slot prematurely. Exhaustion declines new overrides.
class __declspec(uuid("36b4813d-2148-40f0-b19d-059c9fc9b884")) Recordings {
  using Use = std::shared_ptr<Recording>;
  struct Bank {
    ff7r::gpu::Markers markers;
    ff7r::gpu::RecordingPins<Use> pins;
  };
  static constexpr unsigned kBanks = 64;
  Bank banks_[kBanks];
  unsigned active_ = 0;
  uint32_t pending_ = 0, peak_ = 0;
  uint64_t completed_ = 0;
  std::atomic<uint32_t> missed_{0};
  std::mutex mutex_;

 public:
  Use Begin(ID3D12GraphicsCommandList* commands) {
    auto use = TryBegin(commands);
    if (!use) ++missed_;
    return use;
  }

  struct Stats {
    uint64_t completed;
    uint32_t outstanding, peak, missed;
  };

 private:
  Use TryBegin(ID3D12GraphicsCommandList* commands) {
    if (commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return {};
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> list;
    if (FAILED(commands->QueryInterface(IID_PPV_ARGS(&list)))) return {};
    std::lock_guard lock(mutex_);
    for (unsigned i = 0; i < kBanks; ++i) {
      auto& bank = banks_[i];
      auto& markers = bank.markers;
      if (markers.progress.Full()) continue;
      if (!markers.Initialize(commands)) return {};
      if (i == active_) ++active_;
      const auto ticket = markers.progress.Begin();
      auto use = std::make_shared<Recording>();
      const auto slot = (ticket - 1) % ff7r::gpu::Completion::kSlots;
      use->stamp = {markers.buffer->GetGPUVirtualAddress() + sizeof(uint32_t) * slot, ticket};
      bank.pins.Pin(ticket, use);
      if (++pending_ > peak_) peak_ = pending_;
      return use;
    }
    return {};
  }

 public:
  Stats Collect() {
    // The last Release can re-enter add-on callbacks. Do it outside the pool lock.
    std::vector<Use> done;
    std::lock_guard lock(mutex_);
    for (unsigned i = 0; i < active_; ++i) {
      auto& bank = banks_[i];
      auto& progress = bank.markers.progress;
      if (!progress.outstanding) continue;
      bank.markers.Poll();
      for (unsigned j = 0; j < progress.kSlots; ++j) {
        auto& use = bank.pins.slots[j];
        if (use && !progress.pending[j]) done.push_back(std::move(use));
      }
    }
    completed_ += done.size();
    pending_ -= static_cast<uint32_t>(done.size());
    return {completed_, pending_, peak_, missed_.exchange(0)};
  }
};

}  // namespace vegfix
