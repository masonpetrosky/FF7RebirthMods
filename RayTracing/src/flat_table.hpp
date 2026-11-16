// A hash table of 64-bit keys with a 32-bit value each, for the per-frame tables of the batch (build 3 (5c): the
// characters' occurrences and the characters taken, filled anew for each frame's view): open addressing with linear
// probing over a power-of-two array at most half full, emptied in constant time by a generation count, so it allocates
// only when it grows. A slot is in the table when its generation is the table's (0: never; the table's is never 0).
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ff7rt {

class FlatTable {
 public:
  // Every key gone.
  void Clear() {
    size_ = 0;
    if (++generation_ == 0) {  // wrapped: every slot reads as empty again
      for (Slot& s : slots_) s.generation = 0;
      generation_ = 1;
    }
  }
  size_t size() const { return size_; }
  bool Contains(uint64_t key) const { return !slots_.empty() && slots_[Find(key)].generation == generation_; }
  // The value of `key`, which is inserted with 0 when it is not in the table.
  uint32_t& operator[](uint64_t key) {
    if ((size_ + 1) * 2 > slots_.size()) Grow();
    Slot& s = slots_[Find(key)];
    if (s.generation != generation_) {
      s = {key, 0, generation_};
      ++size_;
    }
    return s.value;
  }
  // `key` in the table; false when it was already.
  bool Insert(uint64_t key) {
    const size_t before = size_;
    (*this)[key];
    return size_ != before;
  }
  void Erase(uint64_t key) {
    if (slots_.empty()) return;
    const size_t mask = slots_.size() - 1;
    size_t hole = Find(key);
    if (slots_[hole].generation != generation_) return;
    --size_;
    // Backward shift: each key after the hole in its run moves into it unless its home lies after the hole.
    for (size_t j = hole;;) {
      slots_[hole].generation = 0;
      for (;;) {
        j = (j + 1) & mask;
        if (slots_[j].generation != generation_) return;
        const size_t home = Home(slots_[j].key);
        const bool home_after_hole = hole <= j ? (hole < home && home <= j) : (hole < home || home <= j);
        if (!home_after_hole) break;
      }
      slots_[hole] = slots_[j];
      hole = j;
    }
  }

 private:
  struct Slot {
    uint64_t key = 0;
    uint32_t value = 0;
    uint32_t generation = 0;
  };
  size_t Home(uint64_t key) const {
    key ^= key >> 30;  // splitmix64's finalizer: the keys are hashes, but some only in their high bits
    key *= 0xBF58476D1CE4E5B9ull;
    key ^= key >> 27;
    key *= 0x94D049BB133111EBull;
    key ^= key >> 31;
    return static_cast<size_t>(key) & (slots_.size() - 1);
  }
  // The slot holding `key`, or the empty one where it would go.
  size_t Find(uint64_t key) const {
    const size_t mask = slots_.size() - 1;
    size_t i = Home(key);
    while (slots_[i].generation == generation_ && slots_[i].key != key) i = (i + 1) & mask;
    return i;
  }
  void Grow() {
    std::vector<Slot> old;
    old.swap(slots_);
    slots_.assign(old.empty() ? 1024 : old.size() * 2, Slot{});
    const uint32_t generation = generation_;
    generation_ = 1;
    size_ = 0;
    for (const Slot& s : old)
      if (s.generation == generation) (*this)[s.key] = s.value;
  }
  std::vector<Slot> slots_;
  size_t size_ = 0;
  uint32_t generation_ = 1;
};

}  // namespace ff7rt
