// Offline check of src/heap_views.hpp: where a descriptor's handle lies, and what the slots of the game's descriptor
// heaps show after copies, growth and writes from several threads at once.
//
//   heap_views_test           the checks
//   heap_views_test --time    what following the copies of a frame takes: Kalm's 39,000 of a descriptor each, ten to a
//                             call, from 200 heaps into one
// SPDX-License-Identifier: MIT

#include "heap_views.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <thread>
#include <vector>

namespace {

using npcmotion::HeapTable;

int g_failed = 0;

void Check(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  g_failed += !ok;
}

// Heaps whose descriptors have the handles ReShade 6.9.1 gives the game: its mark in the highest four bits, the heap's
// index above 28 bits for the place in it, and what kind of heap it is in the lowest three; those of heaps with an odd
// index are plain addresses, as they are without ReShade's. It knows which object a handle's heap is, as
// get_descriptor_heap_offset does.
struct Heaps {
  enum class Kind { kViews, kVisible, kSamplers };
  struct Heap {
    uint64_t object = 0;
    uint32_t size = 0;
    Kind kind = Kind::kViews;
    uint32_t step = 32;
  };
  std::map<uint32_t, Heap> by_index;
  mutable std::atomic<uint32_t> asked{0};

  static constexpr uint64_t kMark = 0xF000000000000000, kAddress = 0x24E00000000;
  static uint64_t First(uint32_t index, Kind kind) {
    const uint64_t first = uint64_t{index} << 28;
    if (index % 2 != 0) return kAddress + first;
    return kMark | first | (kind == Kind::kVisible ? 4 : kind == Kind::kSamplers ? 1 : 0);
  }
  HeapTable::Descriptor operator()(uint64_t descriptor) const {
    ++asked;
    const bool marked = (descriptor & kMark) != 0;
    const auto it = by_index.find(static_cast<uint32_t>((marked ? descriptor ^ kMark : descriptor - kAddress) >> 28));
    if (it == by_index.end()) return {};
    const Heap& heap = it->second;
    return {heap.object,
            static_cast<uint32_t>((descriptor & 0xFFFFFF8) / heap.step),
            heap.size,
            heap.step,
            heap.kind != Kind::kSamplers,
            heap.kind == Kind::kVisible};
  }
  uint64_t Of(uint32_t index, uint32_t at) const {
    const auto it = by_index.find(index);
    const Heap heap = it != by_index.end() ? it->second : Heap{};
    return First(index, heap.kind) + uint64_t{at} * heap.step;
  }
  void Write(HeapTable& table, uint32_t index, uint32_t at, uint64_t view) const {
    table.Write(Of(index, at), &view, 1, *this);
  }
  void Copy(HeapTable& table, uint32_t from, uint32_t source, uint32_t to, uint32_t dest, uint32_t count) const {
    HeapTable::Copies(table).Add(Of(from, source), Of(to, dest), count, *this);
  }
};
using Kind = Heaps::Kind;

void Copies() {
  constexpr uint32_t kViews = 2, kOnline = 4, kEmpty = 6, kMore = 5;
  Heaps heaps;
  heaps.by_index = {
      {kViews, {0x1000, 8}}, {kOnline, {0x3000, 64, Kind::kVisible}}, {kEmpty, {0x4000, 8}}, {kMore, {0x5000, 8}}};
  HeapTable table;
  const auto shows = [&](uint32_t at) { return table.View(0x3000, at); };
  Check(shows(0) == 0, "a heap never written shows nothing");
  for (uint32_t i = 0; i < 6; ++i) heaps.Write(table, kViews, i, 100 + i);
  heaps.Copy(table, kViews, 2, kOnline, 10, 4);
  Check(shows(9) == 0 && shows(10) == 102 && shows(13) == 105 && shows(14) == 0,
        "a copy shows its source's views, its neighbours nothing");
  heaps.Copy(table, kViews, 4, kOnline, 10, 4);
  Check(shows(10) == 104 && shows(11) == 105 && shows(12) == 0 && shows(13) == 0,
        "what the source never had written is nothing in the copy");
  heaps.Copy(table, kEmpty, 0, kOnline, 10, 1);
  Check(shows(10) == 0, "a copy from a heap never written shows nothing");
  heaps.Copy(table, 9, 0, kOnline, 11, 1);
  Check(shows(11) == 0, "a copy from no heap at all shows nothing");

  // A call that fills one table from several heaps, one that jumps, and one that reaches past the heap's end.
  heaps.Write(table, kMore, 7, 207);
  HeapTable::Copies call(table);
  call.Add(heaps.Of(kViews, 3), heaps.Of(kOnline, 30), 1, heaps);
  call.Add(heaps.Of(kMore, 7), heaps.Of(kOnline, 31), 1, heaps);
  call.Add(heaps.Of(kViews, 0), heaps.Of(kOnline, 32), 2, heaps);
  call.Add(heaps.Of(kViews, 5), heaps.Of(kOnline, 40), 1, heaps);
  call.Add(heaps.Of(kViews, 1), heaps.Of(kOnline, 63), 2, heaps);
  Check(shows(30) == 103 && shows(31) == 207 && shows(32) == 100 && shows(33) == 101 && shows(34) == 0 &&
            shows(40) == 105 && shows(63) == 101 && shows(64) == 102,
        "one call's copies, side by side and apart");

  heaps.Copy(table, kViews, 0, kOnline, 41, 2);
  heaps.Write(table, kOnline, 41, heaps.Of(kViews, 3));
  Check(shows(41) == heaps.Of(kViews, 3) && shows(42) == 101,
        "a view made in the heap that is drawn from, in a copy's place and with any handle");
  heaps.Copy(table, kViews, 1, kOnline, 41, 1);
  Check(shows(41) == 101, "a copy in its place");
  heaps.Copy(table, kViews, 0, kOnline, 50, 1);
  table.Write(heaps.Of(kViews, 0), nullptr, 1, heaps);
  Check(shows(50) == 0, "a source written with no shader resource view shows none");
}

// One scratch slot for two draws' tables: each keeps what it was given.
void Scratch() {
  constexpr uint32_t kViews = 1, kScratch = 2, kOnline = 4;
  Heaps heaps;
  heaps.by_index = {{kViews, {0x1000, 8}}, {kScratch, {0x2000, 64}}, {kOnline, {0x3000, 64, Kind::kVisible}}};
  HeapTable table;
  const auto shows = [&](uint32_t at) { return table.View(0x3000, at); };
  for (uint32_t i = 0; i < 6; ++i) heaps.Write(table, kViews, i, 100 + i);
  heaps.Copy(table, kViews, 0, kScratch, 5, 2);
  heaps.Copy(table, kScratch, 5, kOnline, 20, 2);
  heaps.Copy(table, kViews, 2, kScratch, 5, 2);
  heaps.Copy(table, kScratch, 5, kOnline, 22, 2);
  Check(shows(20) == 100 && shows(21) == 101 && shows(22) == 102 && shows(23) == 103 && table.View(0x2000, 5) == 102,
        "a slot filled anew leaves the copies made of it");
  heaps.Copy(table, kScratch, 6, kScratch, 7, 1);
  heaps.Copy(table, kViews, 4, kScratch, 6, 1);
  Check(table.View(0x2000, 7) == 103 && table.View(0x2000, 6) == 104, "a copy within one heap");
  heaps.Write(table, kScratch, 6, 300);
  heaps.Copy(table, kScratch, 6, kOnline, 24, 1);
  heaps.Copy(table, kViews, 5, kOnline, 25, 1);
  Check(shows(24) == 300 && shows(25) == 105, "a view made there, and copies from where nothing is copied to");
  HeapTable::Copies(table).Add(0, heaps.Of(kOnline, 25), 1, heaps);
  Check(shows(25) == 0, "a null scratch source clears the copied view");
  npcmotion::HandleSlots slots;
  Check(slots.Room(UINT32_MAX - 1, 4, 8) == nullptr && slots.Empty(), "a range that overflows cannot wrap its storage");
}

void Handles() {
  constexpr uint32_t kA = 2, kSamplers = 4, kOdd = 3, kLarge = 6, kOnline = 8;
  Heaps heaps;
  heaps.by_index = {{kA, {0x1000, 2048}},
                    {kSamplers, {0x2000, 2048, Kind::kSamplers}},
                    {kOdd, {0x3000, 100, Kind::kViews, 24}},
                    {kLarge, {0x4000, 1000000, Kind::kVisible}},
                    {kOnline, {0x6000, 2048, Kind::kVisible}}};
  HeapTable table;
  for (uint32_t i = 0; i < 2048; ++i) heaps.Write(table, kA, i, i + 1);
  heaps.asked = 0;
  {
    HeapTable::Copies call(table);
    for (uint32_t i = 0; i < 2048; ++i) call.Add(heaps.Of(kA, 2047 - i), heaps.Of(kOnline, i), 1, heaps);
  }
  bool right = true;
  for (uint32_t i = 0; i < 2048; ++i) right &= table.View(0x6000, 2047 - i) == i + 1;
  Check(right && heaps.asked == 1, "one question serves all the contiguous copies of one call");
  heaps.Copy(table, kSamplers, 3, kSamplers, 4, 2);
  heaps.Copy(table, kA, 3, 77, 4, 1);
  Check(table.View(0x2000, 4) == 0, "samplers and handles of no heap are passed over");
  for (uint32_t i = 0; i < 100; ++i) heaps.Write(table, kOdd, i, 5000 + i);
  heaps.Copy(table, kOdd, 7, kOnline, 0, 1);
  heaps.Copy(table, kOdd, 99, kOnline, 1, 1);
  Check(table.View(0x6000, 0) == 5007 && table.View(0x6000, 1) == 5099, "handles any number of bytes apart");
  right = true;
  for (uint32_t i = 0; i < 1000000; i += 777) heaps.Copy(table, kA, i % 2048, kLarge, i, 1);
  for (uint32_t i = 0; i < 1000000; i += 777) right &= table.View(0x4000, i) == i % 2048 + 1;
  Check(right, "the large heap the game draws from");

  // No update announces reuse of a copy-only heap's index. The very next call can be for another object.
  heaps.Copy(table, kA, 1, kOnline, 5, 1);
  heaps.by_index[kOnline] = {0x7000, 2048, Kind::kVisible};
  heaps.Copy(table, kA, 5, kOnline, 5, 1);
  Check(table.View(0x7000, 5) == 6 && table.View(0x6000, 5) == 2, "the first copy goes to the replacement heap");
  const uint64_t old = heaps.Of(kOnline, 6);
  heaps.by_index.erase(kOnline);
  HeapTable::Copies(table).Add(heaps.Of(kA, 6), old, 1, heaps);
  Check(table.View(0x7000, 6) == 0, "an unassigned handle cannot write to the last heap");
  heaps.by_index[kOnline] = {0x7000, 2048, Kind::kVisible};

  // The same of one the views are made in, known by its first view; and one of another size at the old one's address.
  heaps.by_index[kA] = {0x8000, 2048};
  heaps.Write(table, kA, 5, 77);
  heaps.Copy(table, kA, 5, kLarge, 0, 1);
  heaps.Copy(table, kA, 6, kLarge, 1, 1);
  Check(table.View(0x4000, 0) == 77 && table.View(0x4000, 1) == 0, "a new heap's views are not the last one's");
  heaps.by_index.erase(kA);
  heaps.by_index[9] = {0x8000, 4096};
  heaps.Write(table, 9, 4000, 78);
  heaps.Copy(table, 9, 4000, kLarge, 0, 1);
  heaps.Copy(table, kA, 5, kLarge, 1, 1);
  Check(table.View(0x4000, 0) == 78 && table.View(0x4000, 1) == 0, "nor known by the old one's handles");

  // One that is copied into goes, and a larger one gets its address: one call fills it from within the old one's slots
  // to far past their end.
  heaps.by_index[10] = {0x9000, 64, Kind::kVisible};
  heaps.Copy(table, 9, 4000, 10, 0, 1);
  heaps.by_index.erase(10);
  heaps.by_index[12] = {0x9000, 4096, Kind::kVisible};
  {
    HeapTable::Copies call(table);
    for (uint32_t i = 0; i < 2000; ++i) call.Add(heaps.Of(9, 4000), heaps.Of(12, 60 + i), 1, heaps);
  }
  right = true;
  for (uint32_t i = 0; i < 2000; ++i) right &= table.View(0x9000, 60 + i) == 78;
  Check(right, "a larger heap at the address of one copied into, filled past the old one's end");

  // A table that goes, and another whose heap has the same handle: a thread's memory of the first is not the second's.
  auto gone = std::make_unique<HeapTable>();
  heaps.Write(*gone, kOnline, 0, 1);
  Check(gone->View(0x7000, 0) == 1, "a view written");
  gone.reset();
  HeapTable second;
  const bool before = second.View(0x7000, 0) == 0;
  heaps.Copy(second, 9, 0, kOnline, 1, 1);
  Check(before && second.View(0x7000, 0) == 0, "a new table does not know the last one's heaps");
}

void ReusedScratch() {
  Heaps heaps;
  heaps.by_index = {{1, {0x1000, 8}}, {3, {0x2000, 8, Kind::kVisible}}, {5, {0x3000, 8, Kind::kVisible}}};
  HeapTable table;
  heaps.Write(table, 1, 0, 100);
  heaps.Write(table, 1, 1, 101);
  heaps.Copy(table, 1, 1, 3, 0, 1);
  // The address of the visible heap now belongs to a scratch heap. The old thread is still copying.
  std::thread([&] {
    heaps.by_index.erase(3);
    heaps.by_index[7] = {0x2000, 8};
    heaps.Copy(table, 1, 0, 7, 0, 1);
  }).join();
  heaps.Copy(table, 7, 0, 5, 0, 1);
  heaps.Copy(table, 1, 1, 7, 0, 1);
  heaps.Copy(table, 7, 0, 5, 1, 1);
  Check(table.View(0x3000, 0) == 100 && table.View(0x3000, 1) == 101,
        "a scratch heap at a visible heap's old address preserves each copy");
}

// Threads that write their own slots of heaps they share: nothing is lost.
void Threads() {
  constexpr uint32_t kThreads = 8, kEach = 4096, kShared = 100;
  Heaps heaps;
  for (uint32_t t = 0; t < kThreads; ++t) heaps.by_index[t] = {0x100000 + uint64_t{t} * 64, kEach};
  // (All the slots at once: a heap that grew under the others' writes would lose them, and the game's do not.)
  for (uint32_t i = 0; i < 3; ++i)
    heaps.by_index[kShared + i] = {0x900000 + uint64_t{i} * 64, kThreads * kEach, Kind::kVisible};
  HeapTable table;
  std::atomic<uint32_t> wrong{0};
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < kThreads; ++t)
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < kEach; ++i) {
        const uint32_t slot = i * kThreads + t;
        heaps.Write(table, t, i, slot + 1);
        heaps.Copy(table, t, i, kShared + i % 3, slot, 1);
        wrong += table.View(0x900000 + uint64_t{i % 3} * 64, slot) != slot + 1;
      }
    });
  for (auto& thread : threads) thread.join();
  for (uint32_t i = 0; i < kEach; ++i)
    for (uint32_t t = 0; t < kThreads; ++t) {
      const uint32_t slot = i * kThreads + t;
      wrong += table.View(0x900000 + uint64_t{i % 3} * 64, slot) != slot + 1;
    }
  Check(wrong == 0, "eight threads copy into the same heaps and none loses a view");
}

void Time() {
  constexpr uint32_t kCalls = 3900, kEach = 10, kCopies = kCalls * kEach;
  constexpr uint32_t kHeaps = 200, kFrames = 200, kOnline = 1000000, kAsked = 300;
  Heaps heaps;
  for (uint32_t h = 0; h < kHeaps; ++h) heaps.by_index[h] = {0x100000 + uint64_t{h} * 256, 2048};
  const uint64_t online = 0x100000 + uint64_t{kHeaps} * 256;
  heaps.by_index[kHeaps] = {online, kOnline, Kind::kVisible};
  HeapTable table;
  for (uint32_t h = 0; h < kHeaps; ++h)
    for (uint32_t i = 0; i < 2048; ++i) heaps.Write(table, h, i, i + 1);
  std::mt19937 random(1);
  std::vector<uint64_t> sources(kCopies);
  for (uint64_t& source : sources) source = heaps.Of(random() % kHeaps, random() % 2048);
  const uint64_t into = heaps.Of(kHeaps, 0);
  using Clock = std::chrono::steady_clock;
  double copying = 0, asking = 0;
  uint32_t at = 0, missed = 0;
  heaps.asked = 0;
  for (uint32_t f = 0; f < kFrames; ++f) {
    const uint32_t begin = at;
    const auto start = Clock::now();
    for (uint32_t call = 0; call < kCalls; ++call) {
      HeapTable::Copies followed(table);
      for (uint32_t i = 0; i < kEach; ++i, at = (at + 1) % kOnline)
        followed.Add(sources[size_t{call} * kEach + i], into + uint64_t{at} * 32, 1, heaps);
    }
    const auto middle = Clock::now();
    for (uint32_t i = 0; i < kAsked; ++i) missed += table.View(online, (begin + i * 117) % kOnline) == 0;
    copying += std::chrono::duration<double, std::milli>(middle - start).count();
    asking += std::chrono::duration<double, std::milli>(Clock::now() - middle).count();
  }
  std::printf("%u copies a frame: %.3f ms (%.1f ns each), %.1f questions; %u views asked for: %.3f ms, %u missed\n",
              kCopies, copying / kFrames, copying * 1e6 / kFrames / kCopies, static_cast<double>(heaps.asked) / kFrames,
              kAsked, asking / kFrames, missed);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) {
    Time();
    return 0;
  }
  Copies();
  Scratch();
  Handles();
  ReusedScratch();
  Threads();
  std::printf("%s\n", g_failed == 0 ? "PASS" : "FAIL");
  return g_failed == 0 ? 0 : 1;
}
