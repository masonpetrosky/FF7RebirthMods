// Which resource view each slot of the game's descriptor heaps shows. The game copies descriptors for nearly every
// draw, 39,000 a frame in Kalm, on the thread that submits its work, and each copy is followed here, though hardly one
// in a hundred is ever asked for. So a copy leaves nothing but the handle it was made from, eight bytes in one array
// for the whole heap, and where that descriptor lies and what it shows is found for who asks.
// SPDX-License-Identifier: MIT

#pragma once

#include <concurrent_unordered_map.h>

#include <algorithm>
#include <atomic>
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

  // Slots `at` to `at` + `count` of a heap of `size`. Never truncate a range when allocating its storage.
  Slot* Room(uint32_t at, uint32_t count, uint32_t size) {
    if (count > UINT32_MAX - at) return nullptr;
    const uint32_t needed = std::max(at + count, size);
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
  Slots* Grow(uint32_t needed) {
    const std::lock_guard lock(growing_);
    Slots* old = slots_.load(std::memory_order_relaxed);
    if (old != nullptr && needed <= old->size) return old;  // another thread was first
    kept_.push_back(std::make_unique<Slots>(needed));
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
    if (count == 0) return;
    // (Asked every time: views are made some tens of times a frame, and a heap that gets the handles of one that is
    // gone must be known by its first.)
    const Descriptor found = ask(descriptor);
    if (found.heap == 0 || !found.views || count > UINT32_MAX - found.at) return;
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
      if (count == 0) return;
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
      if (place.heap != nullptr && !place.heap->copied_into.load(std::memory_order_relaxed))
        place.heap->copied_into.store(true, std::memory_order_relaxed);
      scratch_ = heaps_.scratch_.load(std::memory_order_relaxed);
      // A scratch heap may get the address of a visible heap already copied into.
      if (!scratch_ && place.heap != nullptr && !place.visible) {
        heaps_.scratch_.store(true, std::memory_order_relaxed);
        scratch_ = true;
      }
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
    // (More than one step where a heap was copied from before anything was copied into it.)
    const Heap* in = Find(heap);
    for (int steps = 0; in != nullptr && steps < 4; ++steps) {
      const uint64_t from = in->copies[at];
      if (from == 0) return in->views[at];
      in = Named(from, &at);
    }
    return 0;
  }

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
    if (room == nullptr) return;
    for (uint32_t i = 0; i < count; ++i) room[i].store(handle(i), std::memory_order_relaxed);
  }

  // ReShade can reuse a heap index between copy calls without any intervening update. Only Copies::Add can keep
  // counting through a range, and only for the contiguous destinations of the same call.
  template <typename Ask>
  Place At(uint64_t descriptor, Ask&& ask) {
    const Descriptor found = ask(descriptor);
    if (found.heap == 0) return {};
    return {found.views ? &Of(found.heap) : nullptr, found.at, found.size, found.step, found.visible};
  }

  // Copies where some heap is a scratch space of the game's: copied into, and from there again. (None has been seen.)
  // What is in such a heap's slots may be another's by the time somebody asks, and is taken along at once.
  template <typename Ask>
  void Take(uint64_t from, uint64_t to, uint32_t count, uint32_t step, Ask&& ask) {
    for (uint32_t i = 0; i < count; ++i, from += step, to += step) {
      const Place source = At(from, ask), dest = At(to, ask);
      if (dest.heap == nullptr) continue;
      auto* const slot = dest.heap->copies.Room(dest.at, 1, dest.size);
      if (slot == nullptr) continue;
      const bool scratch = source.heap != nullptr && source.heap->copied_into.load(std::memory_order_relaxed);
      const uint64_t copy = scratch ? source.heap->copies[source.at] : from;
      if (copy == 0) {
        const uint64_t view = source.heap != nullptr ? source.heap->views[source.at] : 0;
        if (auto* direct = dest.heap->views.Room(dest.at, 1, dest.size)) direct->store(view, std::memory_order_relaxed);
      }
      slot->store(copy, std::memory_order_relaxed);
    }
  }

  Heap* Find(uint64_t handle) const {
    // Cache only the mirror storage, keyed by the object ReShade just returned. The table never removes it.
    struct Last {
      uint64_t life = 0, handle = 0;
      Heap* heap = nullptr;
    };
    static thread_local constinit Last last;
    if (last.handle == handle && last.life == life_) return last.heap;
    const auto it = heaps_.find(handle);
    if (it == heaps_.end()) return nullptr;
    last = {life_, handle, it->second.get()};
    return last.heap;
  }

  Heap& Of(uint64_t handle) {
    if (auto* heap = Find(handle)) return *heap;
    // Two threads may both make one. Both use the first to be inserted.
    return *heaps_.insert({handle, std::make_shared<Heap>()}).first->second;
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
