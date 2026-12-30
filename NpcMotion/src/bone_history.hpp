// Only game frames with skinned draws advance the history. Generated presents age entries.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <unordered_set>

namespace npcmotion::runtime {
// Statistics of a frame's draws.
struct Stats {
  uint32_t draws = 0;       // draws whose vertex shader reads PreviousBoneMatrices
  uint32_t fixed = 0;       // animation not updated this frame: previous bones replaced by the current ones
  uint32_t updated = 0;     // animation updated: left as the game bound it
  uint32_t same = 0;        // the game already bound the same buffer twice
  uint32_t unresolved = 0;  // a bone buffer descriptor could not be looked up
};

// A bone buffer as the draws see it: the buffer resource and the byte offset its view starts at.
struct BoneBuffer {
  uint64_t resource = 0;
  uint64_t offset = 0;
  bool operator==(const BoneBuffer&) const = default;
};
struct BoneBufferHash {
  size_t operator()(const BoneBuffer& b) const {
    return std::hash<uint64_t>()(b.resource) ^ (std::hash<uint64_t>()(b.offset) * 0x9E3779B97F4A7C15ull);
  }
};

class BoneHistory {
 public:
  // Return true only when the previous descriptor needs the current bones.
  bool Record(uint32_t frame, const std::atomic<uint64_t>& presents, bool resolved, BoneBuffer current,
              BoneBuffer previous) {
    std::lock_guard lock(mutex_);
    BoneFrame& now = BonesOf(frame, presents.load());
    ++now.stats.draws;
    if (!resolved) {
      ++now.stats.unresolved;
      return false;
    }
    now.buffers.insert(current);
    if (current == previous) {
      ++now.stats.same;
      return false;
    }
    if (!HeldBefore(now, current)) {
      ++now.stats.updated;
      return false;
    }
    ++now.stats.fixed;
    return true;
  }

  // The latest complete frame's statistics (the one before the latest), and how many frames there were.
  Stats LastFrame(uint64_t* frames) {
    std::lock_guard lock(mutex_);
    *frames = count_;
    for (const BoneFrame& f : frames_)
      if (f.order != 0 && f.order + 1 == count_) return f.stats;
    return {};
  }

 private:
  // The BoneMatrices buffers that the draws of one of the game's frames used, by the frame's number in the View buffer
  // bound to them. Until 2026-12-25 one set was swapped for the next at each present. With frame generation a present
  // comes in the middle of a frame's draws, and some come with no frame of the game's behind them.
  struct BoneFrame {
    uint32_t number = 0;
    uint64_t order = 0;    // Sequence number of a frame with skinned draws. Zero means unused.
    uint64_t present = 0;  // the presents before its latest draw
    std::unordered_set<BoneBuffer, BoneBufferHash> buffers;
    Stats stats;
  };
  static constexpr uint32_t kFramesBack =
      8;  // a frame's draws are compared with those of the latest of so many before it,
  static constexpr uint64_t kPresentsBack =
      48;  // drawn at most so many presents ago: older buffers' memory may be another's
  std::mutex mutex_;
  BoneFrame frames_[kFramesBack];
  uint64_t count_ = 0;

  // The frame's set, a new one at its first draw (in place of the oldest). Under mutex_.
  BoneFrame& BonesOf(uint32_t number, uint64_t present) {
    BoneFrame* oldest = &frames_[0];
    for (BoneFrame& f : frames_) {
      if (f.order != 0 && f.number == number && present - f.present <= kPresentsBack) {
        f.present = present;
        return f;
      }
      if (f.order < oldest->order) oldest = &f;
    }
    oldest->number = number;
    oldest->order = ++count_;
    oldest->present = present;
    oldest->buffers.clear();
    oldest->stats = {};
    return *oldest;
  }

  // Whether the frame with skinned draws before `now` used the buffer as BoneMatrices too: the game has not updated the
  // character's animation since. Under mutex_.
  bool HeldBefore(const BoneFrame& now, const BoneBuffer& buffer) {
    const BoneFrame* before = nullptr;
    uint32_t least = kFramesBack + 1;
    for (const BoneFrame& f : frames_) {
      const uint32_t back = now.number - f.number;
      if (f.order == 0 || back == 0 || back >= least || now.present - f.present > kPresentsBack) continue;
      before = &f;
      least = back;
    }
    return before != nullptr && before->buffers.count(buffer) != 0;
  }
};
}  // namespace npcmotion::runtime
