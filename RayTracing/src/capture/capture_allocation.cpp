// Capture buffer ranges, deferred reuse and status words.
// SPDX-License-Identifier: MIT

#include "capture/capture_allocation.hpp"

#include <algorithm>

namespace ff7rt::capture::storage {

bool Retirement::CanReuse(uint64_t taken, uint64_t freed) const {
  if (frame < freed || frame - freed < kQuarantineFrames) return false;
  const auto it = std::lower_bound(pending.begin(), pending.end(), taken);
  return it == pending.end() || *it > freed;
}

bool Allocator::Allocate(uint32_t bytes, Range* range) {
  const uint32_t aligned = (bytes + 255) & ~255u;
  if (aligned < bytes) return false;
  if (aligned == 0) {
    *range = Range{0, 0};
    return true;
  }
  for (auto it = free_.begin(); it != free_.end(); ++it) {
    if (it->bytes < aligned) continue;
    *range = Range{it->offset, aligned, frame_};
    it->offset += aligned;
    it->bytes -= aligned;
    if (it->bytes == 0) free_.erase(it);
    return true;
  }
  return false;
}

bool Allocator::AllocateSlots(uint32_t limit, Range* range) {
  if (limit == 0 || limit > UINT32_MAX / 256) return false;
  if (Allocate(limit * 256, range)) return true;
  // A few live cutouts in every block of 64 can prevent a full allocation
  // while the majority of the slots are free. Do not strand those slots.
  const uint32_t largest = longest_free();
  return largest != 0 && Allocate(largest, range);
}

uint32_t Allocator::longest_free() const {
  uint32_t longest = 0;
  for (const Range& r : free_) longest = std::max(longest, r.bytes);
  return longest;
}

// A range goes back whole: allocations are 256-byte multiples (a range read back keeps its exact size).
void Allocator::Insert(const Range& given) {
  const Range range{given.offset, (given.bytes + 255) & ~255u};
  auto it = std::lower_bound(free_.begin(), free_.end(), range.offset,
                             [](const Range& r, uint32_t offset) { return r.offset < offset; });
  it = free_.insert(it, range);
  if (it + 1 != free_.end() && it->offset + it->bytes == (it + 1)->offset) {
    it->bytes += (it + 1)->bytes;
    free_.erase(it + 1);
  }
  if (it != free_.begin() && (it - 1)->offset + (it - 1)->bytes == it->offset) {
    (it - 1)->bytes += it->bytes;
    free_.erase(it);
  }
}

void Allocator::Free(const Range& range, uint64_t frame) {
  if (range.bytes != 0) quarantine_.push_back({frame, range});
}

void Allocator::FreeNow(const Range& range) {
  if (range.bytes != 0) Insert(range);
}

void Allocator::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, range] = quarantine_[i];
    if (retirement.CanReuse(range.taken, freed)) Insert(range);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

uint64_t Allocator::free_bytes() const {
  uint64_t n = 0;
  for (const Range& r : free_) n += r.bytes;
  return n;
}

bool StatusWords::Take(uint32_t* offset) {
  uint32_t word;
  if (!free_.empty()) {
    word = free_.back();
    free_.pop_back();
  } else if (next_ < capacity_) {
    word = next_++;
  } else {
    return false;
  }
  taken_[word] = frame_;
  ++in_use_;
  *offset = word * 4;
  return true;
}

void StatusWords::Give(uint32_t offset, uint64_t frame) {
  if (offset == kNoWord) return;
  quarantine_.push_back({frame, offset / 4});
  --in_use_;
}

void StatusWords::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, word] = quarantine_[i];
    if (retirement.CanReuse(taken_[word], freed)) free_.push_back(word);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

}  // namespace ff7rt::capture::storage
