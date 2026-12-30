// Capture buffer ranges, deferred reuse, group eviction and status words.
// SPDX-License-Identifier: MIT

#include <algorithm>

#include "capture.hpp"
#include "capture_internal.hpp"
#include "capture_manager.hpp"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Allocator and status words

bool Manager::Impl::Retirement::CanReuse(uint64_t taken, uint64_t freed) const {
  if (frame - freed < kQuarantineFrames) return false;
  const auto it = std::lower_bound(pending.begin(), pending.end(), taken);
  return it == pending.end() || *it > freed;
}

bool Manager::Impl::Allocator::Allocate(uint32_t bytes, Range* range) {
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

bool Manager::Impl::Allocator::AllocateSlots(uint32_t limit, Range* range) {
  if (limit == 0 || limit > UINT32_MAX / 256) return false;
  if (Allocate(limit * 256, range)) return true;
  // A few live cutouts in every block of 64 can prevent a full allocation
  // while the majority of the slots are free. Do not strand those slots.
  const uint32_t largest = longest_free();
  return largest != 0 && Allocate(largest, range);
}

uint32_t Manager::Impl::Allocator::longest_free() const {
  uint32_t longest = 0;
  for (const Range& r : free_) longest = std::max(longest, r.bytes);
  return longest;
}

// A range goes back whole: allocations are 256-byte multiples (a range read back keeps its exact size).
void Manager::Impl::Allocator::Insert(const Range& given) {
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

void Manager::Impl::Allocator::Free(const Range& range, uint64_t frame) {
  if (range.bytes != 0) quarantine_.push_back({frame, range});
}

void Manager::Impl::Allocator::FreeNow(const Range& range) {
  if (range.bytes != 0) Insert(range);
}

void Manager::Impl::Allocator::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, range] = quarantine_[i];
    if (retirement.CanReuse(range.taken, freed)) Insert(range);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

bool Manager::Impl::MemoryShort() const {
  if (short_of_room_) return true;
  for (const Allocator* a :
       {&copies_alloc_, &work_alloc_, &soup_alloc_, &blas_alloc_, &records_alloc_, &mask_alloc_, &albedo_alloc_})
    if (a->total() != 0 && a->free_bytes() * 100 < a->total() * settings_.keep_free_percent) return true;
  return false;
}

void Manager::Impl::DropReplaced() {
  uint64_t oldest = 0;  // the kept group unseen the longest
  uint64_t oldest_frame = ~uint64_t{0};
  kept_groups_ = 0;
  for (auto it = groups_.begin(); it != groups_.end();) {
    Group& g = it->second;
    if (g.replaced_frame == 0 || frame_ - g.last_frame < kReplacedFrames ||
        frame_ - g.replaced_frame < kReplacedFrames) {
      ++it;
      continue;
    }
    if (g.active.stage == Stage::kComplete) {
      if (frame_ - g.last_frame < settings_.keep_unseen_frames) {
        ++kept_groups_;
        if (g.last_frame < oldest_frame) {
          oldest_frame = g.last_frame;
          oldest = it->first;
        }
        ++it;
        continue;
      }
      stats_.kept_dropped_age += settings_.keep_unseen_frames != 0;
    }
    Drop(g);
    it = groups_.erase(it);
  }
  if (kept_groups_ != 0 && MemoryShort()) {
    const auto it = groups_.find(oldest);
    Drop(it->second);
    groups_.erase(it);
    --kept_groups_;
    ++stats_.kept_dropped_room;
  }
  short_of_room_ = false;
}

uint64_t Manager::Impl::Allocator::free_bytes() const {
  uint64_t n = 0;
  for (const Range& r : free_) n += r.bytes;
  return n;
}

bool Manager::Impl::StatusWords::Take(uint32_t* offset) {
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

void Manager::Impl::StatusWords::Give(uint32_t offset, uint64_t frame) {
  if (offset == kNoWord) return;
  quarantine_.push_back({frame, offset / 4});
  --in_use_;
}

void Manager::Impl::StatusWords::Tick(const Retirement& retirement) {
  frame_ = retirement.frame;
  size_t kept = 0;
  for (size_t i = 0; i < quarantine_.size(); ++i) {
    const auto& [freed, word] = quarantine_[i];
    if (retirement.CanReuse(taken_[word], freed)) free_.push_back(word);
    else quarantine_[kept++] = quarantine_[i];
  }
  quarantine_.resize(kept);
}

}  // namespace ff7rt::capture
