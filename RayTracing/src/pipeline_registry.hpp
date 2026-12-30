// Pipeline metadata is published as a unit. Readers cache copies per command list.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace ff7rt::addon {

template <class Info>
class PipelineRegistry {
 public:
  struct Entry {
    uint64_t handle = 0;
    bool known = false;
    Info info{};
  };
  struct Cache {
    uint64_t generation = 0;
    Entry entries[16]{};
  };

  bool Current(const Cache& cache) const { return generation_.load(std::memory_order_acquire) == cache.generation; }

  const Entry& Lookup(Cache& cache, uint64_t handle) const {
    const auto generation = generation_.load(std::memory_order_acquire);
    if (cache.generation != generation) {
      for (auto& e : cache.entries) e.handle = 0;
      cache.generation = generation;
    }
    Entry& entry = cache.entries[((handle >> 6) ^ (handle >> 13)) & 15];
    if (handle && entry.handle == handle) return entry;
    std::shared_lock lock(mutex_);
    const auto it = pipelines_.find(handle);
    entry.handle = handle;
    entry.known = it != pipelines_.end();
    if (entry.known) entry.info = it->second;
    return entry;
  }

  void Publish(uint64_t handle, const Info& info) {
    std::unique_lock lock(mutex_);
    pipelines_[handle] = info;
    generation_.fetch_add(1, std::memory_order_release);
  }

  bool Pending(uint64_t handle, uint32_t ticket) const {
    std::shared_lock lock(mutex_);
    const auto it = pipelines_.find(handle);
    return ticket && it != pipelines_.end() && it->second.water_pending == ticket;
  }

  // A late compile must never replace a different pipeline that reused this address.
  bool FinishWater(uint64_t handle, const Info& info) {
    std::unique_lock lock(mutex_);
    const auto it = pipelines_.find(handle);
    if (!info.water_pending || it == pipelines_.end() || it->second.water_pending != info.water_pending) return false;
    it->second = info;
    it->second.water_pending = 0;
    generation_.fetch_add(1, std::memory_order_release);
    return true;
  }

  bool Take(uint64_t handle, Info& removed) {
    std::unique_lock lock(mutex_);
    const auto it = pipelines_.find(handle);
    if (it == pipelines_.end()) return false;
    removed = it->second;
    pipelines_.erase(it);
    generation_.fetch_add(1, std::memory_order_release);
    return true;
  }

 private:
  mutable std::shared_mutex mutex_;
  std::unordered_map<uint64_t, Info> pipelines_;
  std::atomic<uint64_t> generation_{1};
};

}  // namespace ff7rt::addon
