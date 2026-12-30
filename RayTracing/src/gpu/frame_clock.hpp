// The game's frames, told among ReShade's presents. With frame generation the present event comes for every frame
// shown, two to six for one the game renders, from Streamline's own thread and at any point of the next frame's
// recording. What this add-on counts in presents (how lately a pass of ours ran, how long a frame's captured draws
// keep, the log's times "a present") means the game's frames: a present that shows nothing new of the game's is passed
// over, and with frame generation off every one counts.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace ff7rt {

// A log interval counts both rendered frames and the presents that included
// generated frames. The first sample excludes all activity before activation.
class FrameWindow {
 public:
  struct Counts {
    uint64_t rendered;
    uint64_t shown;
  };
  void Add(uint64_t shown) {
    if (!started_) {
      before_ = shown - 1;
      started_ = true;
    }
    ++rendered_;
    latest_ = shown;
  }
  Counts Take() {
    const Counts result{rendered_, latest_ - before_};
    before_ = latest_;
    rendered_ = 0;
    return result;
  }

 private:
  uint64_t rendered_ = 0, before_ = 0, latest_ = 0;
  bool started_ = false;
};

class FrameClock {
 public:
  // At each present, with the game's count of its frames so far: true at the first one since that count moved, false
  // at those after it. Where it stands still for longer the game shows no world (the title, a loading screen, a film),
  // and each present counts again.
  bool AtPresent(uint64_t rendered) {
    if (rendered != rendered_) {
      rendered_ = rendered;
      passed_over_ = 0;
      return true;
    }
    if (passed_over_ == kMostShown) return true;
    ++passed_over_;
    return false;
  }

 private:
  static constexpr uint32_t kMostShown = 12;  // six shown for one rendered at the most, and a frame twice as long
  uint64_t rendered_ = 0;
  uint32_t passed_over_ = 0;
};

}  // namespace ff7rt
