// What every bind and draw of the game's asks of an add-on, thousands of times a frame on the thread that submits the
// game's work, kept by each thread from the last time it asked.
// SPDX-License-Identifier: MIT

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace ff7r {

// An add-on's data of an object of ReShade's (a command list). ReShade finds them among everybody's by their GUIDs,
// behind a virtual call; here a thread that asks for the same object again has them from the last time. Data are to be
// made and ended here too, or a thread may keep those of an object that is gone.
template <typename Data>
class OwnData {
 public:
  template <typename Object>
  static Data* Create(Object* object) {
    Data* data = object->template create_private_data<Data>();
    changes_.fetch_add(1, std::memory_order_release);
    return data;
  }
  template <typename Object>
  static void Destroy(Object* object) {
    object->template destroy_private_data<Data>();
    changes_.fetch_add(1, std::memory_order_release);
  }
  // A synchronous callback followed by a native call can reject a recycled object before looking up its data.
  static uint64_t Generation() { return changes_.load(std::memory_order_acquire); }
  template <typename Object>
  static Data* Of(Object* object) {
    struct Last {
      const void* object = nullptr;
      uint64_t changes = 0;
      Data* data = nullptr;
    };
    static thread_local constinit Last last;
    const uint64_t changes = Generation();
    if (last.object != object || last.changes != changes)
      last = {object, changes, object->template get_private_data<Data>()};
    return last.data;
  }

 private:
  static inline std::atomic<uint64_t> changes_{1};
};

// What a map behind a lock says of a handle, where the map changes only now and then: as pipelines come and go.
// `Map`: a type that names the map.
template <typename Map, typename Answer>
class Recent {
 public:
  // The map is another one. For who changed it, before it lets go of the map's lock.
  static void Changed() { changes_.fetch_add(1, std::memory_order_release); }

  // `ask()`, which reads the map under its lock, or what it said the last time where the map is still the same.
  template <typename Ask>
  static Answer Of(uint64_t handle, Ask&& ask) {
    struct Kept {
      uint64_t handle = 0, changes = 0;
      Answer answer{};
    };
    static constexpr unsigned kBits = 12;  // (some hundreds of pipelines a frame, few of them in one place)
    static thread_local std::unique_ptr<Kept[]> kept;
    if (kept == nullptr) kept = std::make_unique<Kept[]>(size_t{1} << kBits);
    // (Read before the map is: a change in between has the thread ask again.)
    const uint64_t changes = changes_.load(std::memory_order_acquire);
    // (Handles are addresses of objects, whose low bits are all alike.)
    Kept& last = kept[((handle >> 4) * 0x9E3779B97F4A7C15ull) >> (64 - kBits)];
    if (last.handle != handle || last.changes != changes) last = {handle, changes, ask()};
    return last.answer;
  }

 private:
  static inline std::atomic<uint64_t> changes_{1};
};

}  // namespace ff7r
