// Streamline may give us a native command list, a ReShade list or a wrapper known only to the game.
// In the last case, try the list this thread was recording, if it is still the same object.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace npcmotion {

template <typename Data>
class CommandLists {
 public:
  struct Key {
    void* list = nullptr;
    uint64_t serial = 0;
  };

  Key Add(void* list, void* native, Data* data) {
    const std::unique_lock lock(mutex_);
    const Entry entry{data, ++serial_};
    entries_[list] = entry;
    if (native) entries_[native] = entry;
    return {list, entry.serial};
  }

  void Remove(void* list, void* native) {
    const std::unique_lock lock(mutex_);
    entries_.erase(list);
    entries_.erase(native);
  }

  // Keep the read lock for every access to the list's data. Removal precedes their destruction on any thread.
  struct Read {
    std::shared_lock<std::shared_mutex> lock;
    Data* data = nullptr;
  };
  Read Find(void* list, Key fallback = {}) const {
    Read read{std::shared_lock(mutex_)};
    if (const auto it = entries_.find(list); it != entries_.end()) {
      read.data = it->second.data;
    } else if (fallback.list) {
      const auto last = entries_.find(fallback.list);
      if (last != entries_.end() && last->second.serial == fallback.serial) read.data = last->second.data;
    }
    return read;
  }

  // Take a native reference before releasing the lock. GPU resource creation can then run outside the lock.
  auto Acquire(void* list, Key fallback) const {
    const auto read = Find(list, fallback);
    auto* native = read.data ? read.data->native_list : nullptr;
    if (native) native->AddRef();
    return native;
  }

 private:
  struct Entry {
    Data* data;
    uint64_t serial;
  };
  mutable std::shared_mutex mutex_;
  std::unordered_map<void*, Entry> entries_;
  uint64_t serial_ = 0;
};

}  // namespace npcmotion
