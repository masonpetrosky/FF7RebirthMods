// GPU-independent range and status-word retirement for capture command lists.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace ff7rt::capture::storage {

inline constexpr uint32_t kQuarantineFrames = 32;
inline constexpr uint32_t kNoWord = 0xFFFFFFFFu;

// A list may still run after the usual quarantine. Only hold allocations it could have seen, so that
// one old list cannot stop newer allocations being recycled.
struct Retirement {
  uint64_t frame;
  std::vector<uint64_t> pending;
  bool CanReuse(uint64_t taken, uint64_t freed) const;
};
struct Range {
  uint32_t offset = 0, bytes = 0;
  uint64_t taken = 0;  // earliest frame it could have been used (0 for ranges reconstructed from slot numbers)
};
// First fit over one buffer, 256-byte aligned; freed ranges wait at least kQuarantineFrames before reuse (a list
// recorded earlier may still write or read them), unless the GPU is known to be done with them (FreeNow).
class Allocator {
 public:
  void Reset(uint32_t start, uint32_t bytes) {
    total_ = bytes;
    free_ = {{start, bytes}};
    frame_ = 0;
    quarantine_.clear();
  }
  bool Allocate(uint32_t bytes, Range* range);
  // Mask and albedo rounds can use a shorter span when the pool is fragmented.
  bool AllocateSlots(uint32_t limit, Range* range);
  void Free(const Range& range, uint64_t frame);
  void FreeNow(const Range& range);
  void Tick(const Retirement& retirement);
  uint64_t free_bytes() const;
  uint32_t longest_free() const;  // one unbroken range
  uint64_t in_use() const { return total_ - free_bytes(); }
  uint64_t total() const { return total_; }

 private:
  uint64_t frame_ = 0;
  void Insert(const Range& range);
  uint64_t total_ = 0;
  std::vector<Range> free_;
  std::vector<std::pair<uint64_t, Range>> quarantine_;
};
// Status words (4 bytes) at the start of the copies or work buffer: one per request, taken when the request is
// planned and given back once its outcome is known or it is dropped; reused after the quarantine with a new ticket.
class StatusWords {
 public:
  void Reset(uint32_t words) {
    capacity_ = words;
    taken_.resize(words);
    next_ = in_use_ = 0;
    free_.clear();
    frame_ = 0;
    quarantine_.clear();
  }
  bool Take(uint32_t* offset);                 // its byte offset
  void Give(uint32_t offset, uint64_t frame);  // kNoWord: nothing
  void Tick(const Retirement& retirement);
  uint32_t in_use() const { return in_use_; }

 private:
  uint64_t frame_ = 0;
  uint32_t capacity_ = 0, next_ = 0, in_use_ = 0;
  std::vector<uint32_t> free_;
  std::vector<uint64_t> taken_;
  std::vector<std::pair<uint64_t, uint32_t>> quarantine_;
};

}  // namespace ff7rt::capture::storage
