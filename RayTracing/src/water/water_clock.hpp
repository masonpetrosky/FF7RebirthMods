// Material age follows the game's frames. A frame can have any number of water draws.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace ff7rt::water {

class MaterialClock {
 public:
  void Tick() { ++frame_; }
  uint32_t Stamp() const { return static_cast<uint32_t>(frame_); }
  uint32_t Draw() {
    last_water_ = frame_;
    return Stamp();
  }
  bool Recent() const { return last_water_ != 0 && frame_ - last_water_ <= 8; }

 private:
  uint64_t frame_ = 1, last_water_ = 0;
};

}  // namespace ff7rt::water
