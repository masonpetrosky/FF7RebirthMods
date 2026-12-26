// Which resource view each slot of the game's descriptor heaps shows. The game copies descriptors for nearly every
// draw, 39,000 a frame in Kalm, on the thread that submits its work, and each copy is followed here, though hardly one
// in a hundred is ever asked for. So a copy leaves nothing but the handle it was made from, eight bytes in one array
// for the whole heap, and where that descriptor lies and what it shows is found for who asks.
// SPDX-License-Identifier: MIT

#pragma once

#include <concurrent_unordered_map.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>

namespace npcmotion {

// A handle for each slot of a heap, 0 where none was ever put. Any thread may read and write.
class HandleSlots {
 public:
  using Slot = std::atomic<uint64_t>;

  uint64_t operator[](uint32_t at) const {
    const Slots* slots = slots_.load(std::memory_order_acquire);
    return slots != nullptr && at < slots->size ? slots->all[at].load(std::memory_order_relaxed) : 0;
  }

  // Slots `at` to `at` + `count` of a heap of `size`.
  Slot* Room(uint32_t at, uint32_t count, uint32_t size) {
    const uint64_t needed = std::max<uint64_t>(uint64_t{at} + count, size);
    Slots* slots = slots_.load(std::memory_order_acquire);
    if (slots == nullptr || needed > slots->size) slots = Grow(needed);
    return slots->all.get() + at;
  }
  bool Empty() const { return slots_.load(std::memory_order_acquire) == nullptr; }

 private:
  struct Slots {
    explicit Slots(uint32_t n) : size(n), all(std::make_unique<Slot[]>(n)) {}
    const uint32_t size;
    const std::unique_ptr<Slot[]> all;
  };

  // (A new heap may get the address of one that is gone, and be the larger: room for all of it at the first slot asked
  // for, as Copies goes on from there without asking. The old slots stay until the mirror goes, for a thread that still
  // reads them.)
  Slots* Grow(uint64_t needed) {
    const std::lock_guard lock(growing_);
    Slots* old = slots_.load(std::memory_order_relaxed);
    if (old != nullptr && needed <= old->size) return old;  // another thread was first
    kept_.push_back(std::make_unique<Slots>(static_cast<uint32_t>(needed)));
    Slots* slots = kept_.back().get();
    for (uint32_t i = 0; old != nullptr && i < old->size; ++i)
      slots->all[i].store(old->all[i].load(std::memory_order_relaxed), std::memory_order_relaxed);
    slots_.store(slots, std::memory_order_release);
    return slots;
  }

  std::atomic<Slots*> slots_{nullptr};
  std::mutex growing_;
  std::vector<std::unique_ptr<Slots>> kept_;
};

// The heaps, by the object each is and by its descriptors' handles. None is ever taken out.
class HeapTable {
  struct Heap {
    HandleSlots copies;  // where a slot is a copy: the descriptor's it was made from
    HandleSlots views;   // where it is none: the shader resource view written there
    std::atomic<bool> copied_into{false};
    std::atomic<uint64_t> first{0}, bytes{0};  // the handles it is known by (Name)
  };

 public:
  HeapTable() : life_(NextLife()) {}
  HeapTable(const HeapTable&) = delete;
  HeapTable& operator=(const HeapTable&) = delete;

  // What a descriptor's handle is found to be.
  struct Descriptor {
    uint64_t heap = 0;     // the heap's handle, 0 where there is none
    uint32_t at = 0;       // the slot in it
    uint32_t size = 0;     // how many slots it has
    uint32_t step = 0;     // from one slot's handle to the next one's
    bool views = false;    // a heap of resource views, not of samplers
    bool visible = false;  // to shaders: draws read it, and Direct3D lets nobody copy from it
  };

  // The slots from handle `descriptor` on show these `count` views from now on; nothing without `views`. `ask` says
  // of a handle what it is, here and below.
  template <typename Ask>
  void Write(uint64_t descriptor, const uint64_t* views, uint32_t count, Ask&& ask) {
    // (Asked every time: views are made some tens of times a frame, and a heap that gets the handles of one that is
    // gone must be known by its first.)
    const Descriptor found = ask(descriptor);
    if (found.heap == 0 || !found.views) return;
    Heap& heap = Of(found.heap);
    Name(heap, descriptor - uint64_t{found.at} * found.step, found);
    Put(heap.views, found, count, [&](uint32_t i) { return views != nullptr ? views[i] : 0; });
    if (!heap.copies.Empty()) Put(heap.copies, found, count, [](uint32_t) { return uint64_t{0}; });
  }

  // The copies of one call of the game's, which fills a table slot after slot.
  class Copies {
   public:
    explicit Copies(HeapTable& heaps) : heaps_(heaps) {}

    // `count` descriptors from the handle `from` on are copied to where `to` is.
    template <typename Ask>
    void Add(uint64_t from, uint64_t to, uint32_t count, Ask&& ask) {
      if (to != next_ || count > room_) Begin(to, count, ask);
      if (slots_ != nullptr) {
        if (scratch_) [[unlikely]]
          heaps_.Take(from, to, count, step_, ask);
        else
          for (uint32_t i = 0; i < count; ++i) slots_[i].store(from + uint64_t{i} * step_, std::memory_order_relaxed);
        slots_ += count;
      }
      next_ += uint64_t{count} * step_;
      room_ -= count;
    }

   private:
    template <typename Ask>
    void Begin(uint64_t to, uint32_t count, Ask&& ask) {
      const Place place = heaps_.At(to, ask);
      slots_ = place.heap != nullptr ? place.heap->copies.Room(place.at, count, place.size) : nullptr;
      if (place.heap != nullptr && !place.heap->copied_into.load(std::memory_order_relaxed)) {
        place.heap->copied_into.store(true, std::memory_order_relaxed);
        if (!place.visible) heaps_.scratch_.store(true, std::memory_order_relaxed);
      }
      scratch_ = heaps_.scratch_.load(std::memory_order_relaxed);
      next_ = to;
      step_ = place.step;
      room_ = std::max(place.size - std::min(place.at, place.size), count);
    }

    HeapTable& heaps_;
    HandleSlots::Slot* slots_ = nullptr;  // for `next_`; none in a heap whose slots show no views (samplers)
    uint64_t next_ = 0;                   // the handle after the last one copied to
    uint32_t room_ = 0, step_ = 0;
    bool scratch_ = false;
  };

  // The view a slot of a heap shows, for the draws, which nearly all ask of the same heap.
  uint64_t View(uint64_t heap, uint32_t at) const {
    struct Last {
      uint64_t life = 0, handle = 0;
      const Heap* heap = nullptr;
    };
    static thread_local constinit Last last;
    if (last.handle != heap || last.life != life_) {
      const auto it = heaps_.find(heap);
      if (it == heaps_.end()) return 0;
      last = {life_, heap, it->second.get()};
    }
    // (More than one step where a heap was copied from before anything was copied into it.)
    const Heap* in = last.heap;
    for (int steps = 0; in != nullptr && steps < 4; ++steps) {
      const uint64_t from = in->copies[at];
      if (from == 0) return in->views[at];
      in = Named(from, &at);
    }
    return 0;
  }

  // How many uses of a heap's handles a thread makes before it asks again whose they are: as a heap may go and another
  // get them. (The heap the game draws from has some thousands a frame.)
  static constexpr uint32_t kUses = 4096;

 private:
  // Where a descriptor lies.
  struct Place {
    Heap* heap = nullptr;  // none: unknown, or samplers
    uint32_t at = 0, size = 0, step = 0;
    bool visible = false;
  };

  template <typename Handle>
  static void Put(HandleSlots& slots, const Descriptor& found, uint32_t count, Handle&& handle) {
    HandleSlots::Slot* const room = slots.Room(found.at, count, found.size);
    for (uint32_t i = 0; i < count; ++i) room[i].store(handle(i), std::memory_order_relaxed);
  }

  // The place of a handle. A heap's handles follow one another evenly, as the game counts from one to the next itself:
  // what `ask` says of one tells the others, and a thread keeps the spans it met.
  template <typename Ask>
  Place At(uint64_t descriptor, Ask&& ask) {
    struct Span {
      uint64_t life = 0, first = 0, bytes = 0;
      Heap* heap = nullptr;
      uint32_t size = 0, shift = 0, uses = 0;
      bool visible = false;
    };
    static constexpr unsigned kBits = 9;
    static thread_local std::unique_ptr<Span[]> spans;
    if (spans == nullptr) spans = std::make_unique<Span[]>(size_t{1} << kBits);
    // (By the megabyte: a heap of the usual few thousand slots is in one, the one the game draws from in several.)
    Span& span = spans[((descriptor >> 20) * 0x9E3779B97F4A7C15ull) >> (64 - kBits)];
    if (const uint64_t into = descriptor - span.first; into < span.bytes && span.life == life_ && span.uses != 0) {
      --span.uses;
      return {span.heap, static_cast<uint32_t>(into >> span.shift), span.size, 1u << span.shift, span.visible};
    }
    const Descriptor found = ask(descriptor);
    if (found.heap == 0) return {};
    Heap* const heap = found.views ? &Of(found.heap) : nullptr;
    if (std::has_single_bit(found.step)) {
      const auto shift = static_cast<uint32_t>(std::countr_zero(found.step));
      span = {life_,
              descriptor - (uint64_t{found.at} << shift),
              uint64_t{found.size} << shift,
              heap,
              found.size,
              shift,
              kUses,
              found.visible};
    }
    return {heap, found.at, found.size, found.step, found.visible};
  }

  // Copies where some heap is a scratch space of the game's: copied into, and from there again. (None has been seen.)
  // What is in such a heap's slots may be another's by the time somebody asks, and is taken along at once.
  template <typename Ask>
  void Take(uint64_t from, uint64_t to, uint32_t count, uint32_t step, Ask&& ask) {
    for (uint32_t i = 0; i < count; ++i, from += step, to += step) {
      const Place source = At(from, ask), dest = At(to, ask);
      if (dest.heap == nullptr) continue;
      const bool scratch = source.heap != nullptr && source.heap->copied_into.load(std::memory_order_relaxed);
      const uint64_t copy = scratch ? source.heap->copies[source.at] : from;
      if (copy == 0)
        dest.heap->views.Room(dest.at, 1, dest.size)->store(source.heap->views[source.at], std::memory_order_relaxed);
      dest.heap->copies.Room(dest.at, 1, dest.size)->store(copy, std::memory_order_relaxed);
    }
  }

  Heap& Of(uint64_t handle) {
    auto it = heaps_.find(handle);
    // (Two threads may both make one: the first in stays, and both have it.)
    if (it == heaps_.end()) it = heaps_.insert({handle, std::make_shared<Heap>()}).first;
    return *it->second;
  }

  // The descriptors from the handle `first` on are this heap's from now on.
  void Name(Heap& heap, uint64_t first, const Descriptor& found) {
    const uint64_t bytes = uint64_t{found.size} * found.step;
    if (heap.first.load(std::memory_order_relaxed) == first && heap.bytes.load(std::memory_order_relaxed) == bytes)
      return;
    const std::unique_lock lock(naming_);
    // (Whose they were is known by them no longer, nor this heap by those of one that was at its address.)
    for (auto it = named_.begin(); it != named_.end();) {
      const bool taken = it->first < first + bytes && first < it->first + it->second.bytes;
      if (!taken && it->second.heap != &heap) {
        ++it;
        continue;
      }
      it->second.heap->bytes.store(0, std::memory_order_relaxed);
      it = named_.erase(it);
    }
    named_[first] = {bytes, found.step, &heap};
    heap.first.store(first, std::memory_order_relaxed);
    heap.bytes.store(bytes, std::memory_order_relaxed);
  }

  // The heap with this descriptor, and which slot it is; none where no view was ever written into it.
  const Heap* Named(uint64_t descriptor, uint32_t* at) const {
    const std::shared_lock lock(naming_);
    const auto next = named_.upper_bound(descriptor);
    if (next == named_.begin()) return nullptr;
    const auto& [first, span] = *std::prev(next);
    if (descriptor - first >= span.bytes) return nullptr;
    *at = static_cast<uint32_t>((descriptor - first) / span.step);
    return span.heap;
  }

  static uint64_t NextLife() {
    static std::atomic<uint64_t> lives{0};
    return ++lives;
  }
  struct Hash {
    size_t operator()(uint64_t handle) const { return std::hash<uint64_t>()(handle); }
  };
  struct NamedSpan {
    uint64_t bytes = 0;
    uint32_t step = 0;
    Heap* heap = nullptr;
  };

  const uint64_t life_;  // so that no thread takes the heap of a table that is gone for this one's
  std::atomic<bool> scratch_{false};
  concurrency::concurrent_unordered_map<uint64_t, std::shared_ptr<Heap>, Hash> heaps_;
  mutable std::shared_mutex naming_;
  std::map<uint64_t, NamedSpan> named_;  // by a heap's first handle, the heaps that had a view written
};

}  // namespace npcmotion
