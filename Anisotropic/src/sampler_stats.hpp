// SPDX-License-Identifier: MIT
#pragma once
#include <bit>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

namespace anisotropic {
// An anisotropic sampler as the game asked for it.
struct SamplerKey {
  uint32_t filter, address_u, address_v, address_w, compare;
  float max_anisotropy, mip_lod_bias, min_lod, max_lod;

  auto Tie() const {
    return std::make_tuple(filter, address_u, address_v, address_w, compare, std::bit_cast<uint32_t>(max_anisotropy),
                           std::bit_cast<uint32_t>(mip_lod_bias), std::bit_cast<uint32_t>(min_lod),
                           std::bit_cast<uint32_t>(max_lod));
  }
  bool operator<(const SamplerKey& other) const { return Tie() < other.Tie(); }
};

// Aggregate across simultaneous devices. The last device releases the history.
// Snapshots stay valid if the overlay is reading while another thread creates a sampler.
class SamplerStats {
 public:
  static constexpr size_t kLimit = 64;
  struct Snapshot {
    std::map<SamplerKey, uint64_t> descriptions;
    uint64_t omitted = 0;
  };

  void Attach() {
    std::lock_guard lock(mutex_);
    ++devices_;
  }
  bool Detach() {
    std::lock_guard lock(mutex_);
    if (!devices_ || --devices_) return false;
    data_ = {};
    cached_.reset();
    return true;
  }
  bool Record(const SamplerKey& key) {
    std::lock_guard lock(mutex_);
    cached_.reset();
    auto& descriptions = data_.descriptions;
    if (descriptions.size() >= kLimit && !descriptions.contains(key)) {
      ++data_.omitted;
      return false;
    }
    return descriptions[key]++ == 0;
  }
  std::shared_ptr<const Snapshot> Read() {
    std::lock_guard lock(mutex_);
    if (!cached_) cached_ = std::make_shared<const Snapshot>(data_);
    return cached_;
  }

 private:
  std::mutex mutex_;
  size_t devices_ = 0;
  Snapshot data_;
  std::shared_ptr<const Snapshot> cached_;
};
}  // namespace anisotropic
