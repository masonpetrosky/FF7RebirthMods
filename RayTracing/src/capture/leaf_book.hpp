// The book owns CPU slots. No borrowed CPU descriptor survives an event.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ff7rt::leaf {
enum class ViewKind : uint8_t { absent, srv, uav };
enum class Issue : uint8_t {
  ok,
  inactive,
  badTable,
  differentHeap,
  unknownCopy,
  unknownView,
  tooOld,
  wrongKind,
  noSpace,
  count
};

// The caller serializes mutations and keeping the returned descriptor through CopyDescriptors.
// 'source' is only a name. We never resolve it to a D3D object after its write event.
// If a source is replaced after copying, the old CPU snapshot can still be used for a while.
// Cache collisions and expired snapshots are misses. Neither is a licence to use a newer view.
template <uint32_t Capacity = 131072, uint32_t Retired = 4096, uint32_t Destinations = 262144>
class Book {
  static_assert(Capacity && Retired && Destinations);
  struct Version {
    uint64_t written = 0;
    uint32_t slot = 0;
    ViewKind kind = ViewKind::absent;
  };
  struct Entry {
    Version current{};
    uint64_t previous = 0;
  };
  struct Retained {
    Version old{};
    uint64_t id = 0;
  };
  struct Copy {
    uint32_t heap = 0, index = 0;
    uint64_t source = 0, when = 0;
  };
  std::vector<Retained> retired_ = std::vector<Retained>(Retired);
  std::vector<Copy> copies_ = std::vector<Copy>(Destinations);
  std::unordered_map<uint64_t, Entry> views_;
  uint64_t writes_ = 0, rotations_ = 0;
  uint32_t fresh_ = 0;
  bool usable_ = true;
  static uint32_t Place(uint32_t heap, uint32_t index) { return (heap * 65537u + index) % Destinations; }

 public:
  static constexpr uint32_t slots = Capacity + Retired;
  uint32_t Size() const { return fresh_; }
  bool Available() const { return usable_; }
  void Disable() { usable_ = false; }
  // Make a snapshot from a known CPU-only source in this event. Also record non-view
  // writes to a previously watched slot so a former SRV cannot survive a CBV write.
  template <class Save>
  void Write(uint64_t source, ViewKind kind, Save save) {
    if (!usable_ || !source) return;
    auto it = views_.find(source);
    if (it == views_.end() && kind == ViewKind::absent) return;
    uint32_t slot = 0;
    if (it == views_.end()) {
      if (fresh_ >= Capacity) {
        usable_ = false;
        return;
      }
      it = views_.try_emplace(source).first;
      slot = fresh_++;
    } else {
      const uint32_t at = static_cast<uint32_t>(rotations_ % Retired);
      auto& retained = retired_[at];
      slot = retained.id ? retained.old.slot : Capacity + at;
      retained = {it->second.current, ++rotations_};
      it->second.previous = retained.id;
    }
    if (kind != ViewKind::absent) save(slot);
    it->second.current = {++writes_, slot, kind};
  }
  // Copies in a single range usually share source and destination heaps.
  void Publish(uint32_t heap, uint32_t index, uint32_t count, uint64_t source, uint32_t step) {
    if (!usable_ || !heap) return;
    for (uint32_t i = 0; i < count; i++) {
      const uint32_t dst = index + i;
      copies_[Place(heap, dst)] = {heap, dst, source ? source + uint64_t{i} * step : 0, writes_};
    }
  }
  Issue Lookup(uint32_t heap, uint32_t index, ViewKind kind, uint32_t& slot, uint64_t* generation = nullptr) const {
    if (!usable_) return Issue::noSpace;
    const Copy& c = copies_[Place(heap, index)];
    if (!heap || c.heap != heap || c.index != index || !c.source) return Issue::unknownCopy;
    const auto it = views_.find(c.source);
    if (it == views_.end()) return Issue::unknownView;
    const auto& entry = it->second;
    Version v = entry.current;
    if (v.written > c.when) {
      if (!entry.previous) return Issue::tooOld;
      const auto& past = retired_[(entry.previous - 1) % Retired];
      if (past.id != entry.previous || past.old.written > c.when) return Issue::tooOld;
      v = past.old;
    }
    if (v.kind != kind || kind == ViewKind::absent) return Issue::wrongKind;
    if (generation) *generation = v.written;
    slot = v.slot;
    return Issue::ok;
  }
};
}  // namespace ff7rt::leaf
