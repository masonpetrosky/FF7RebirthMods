// Offline check of common/recent.hpp: what a thread keeps from the last time it asked is never of an object that is
// gone, nor of a map as it was before a change.
//
//   recent_test           the checks
//   recent_test --time    a lookup of a pipeline as every bind makes it: the map behind its lock, and what is kept
// SPDX-License-Identifier: MIT

#include "common/recent.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

int g_failed = 0;

void Check(bool ok, const char* what) {
  std::printf("%s: %s\n", ok ? "ok" : "FAILED", what);
  g_failed += !ok;
}

// An object as ReShade's command lists are, with one add-on's data and a count of the questions.
struct Object {
  void* data = nullptr;
  int asked = 0;
  template <typename T>
  T* create_private_data() {
    data = new T();
    return static_cast<T*>(data);
  }
  template <typename T>
  void destroy_private_data() {
    delete static_cast<T*>(data);
    data = nullptr;
  }
  template <typename T>
  T* get_private_data() {
    ++asked;
    return static_cast<T*>(data);
  }
};

struct Data {
  int value = 0;
};
using Own = ff7r::OwnData<Data>;

void Objects() {
  Object a, b;
  Check(Own::Of(&a) == nullptr, "an object without data has none");
  Data* const of_a = Own::Create(&a);
  Data* const of_b = Own::Create(&b);
  Check(Own::Of(&a) == of_a && Own::Of(&b) == of_b && Own::Of(&a) == of_a, "each object has its own data");
  const int before = a.asked;
  for (int i = 0; i < 100; ++i) Own::Of(&a);
  Check(a.asked == before, "the same object again is not asked");
  Own::Destroy(&a);
  Check(Own::Of(&a) == nullptr, "data that are gone are not kept");
  Data* const again = Own::Create(&a);
  Check(Own::Of(&a) == again, "a new object at the same address has its own");
  Own::Destroy(&a);
  Own::Destroy(&b);
}

struct Names;
using Kept = ff7r::Recent<Names, uint64_t>;

std::shared_mutex g_mutex;
std::unordered_map<uint64_t, uint64_t> g_map;
std::atomic<uint64_t> g_asked{0};

uint64_t Ask(uint64_t handle) {
  ++g_asked;
  std::shared_lock lock(g_mutex);
  const auto it = g_map.find(handle);
  return it != g_map.end() ? it->second : 0;
}
void Set(uint64_t handle, uint64_t value) {
  std::unique_lock lock(g_mutex);
  g_map[handle] = value;
  Kept::Changed();
}

void Maps() {
  const auto of = [](uint64_t handle) { return Kept::Of(handle, [&] { return Ask(handle); }); };
  Check(of(0x1000) == 0, "what the map does not have");
  Set(0x1000, 7);
  Check(of(0x1000) == 7 && of(0x2000) == 0, "a change of the map is seen");
  const uint64_t before = g_asked;
  for (int i = 0; i < 100; ++i) of(0x1000);
  Check(g_asked == before, "the same handle again does not ask the map");
  bool right = true;
  for (uint64_t h = 1; h <= 5000; ++h) Set(h * 64, h);
  for (int round = 0; round < 2; ++round)
    for (uint64_t h = 1; h <= 5000; ++h) right &= of(h * 64) == h;
  Check(right, "more handles than are kept: each its own answer");

  // One thread writes a handle's number up, the others read: no answer older than the last one seen.
  std::atomic<bool> stop{false};
  std::atomic<int> back{0};
  Set(0x7000, 1);
  std::vector<std::thread> readers;
  for (int t = 0; t < 4; ++t)
    readers.emplace_back([&] {
      for (uint64_t last = 0; !stop;) {
        const uint64_t now = of(0x7000);
        back += now < last;
        last = now;
      }
    });
  for (uint64_t i = 2; i <= 20000; ++i) Set(0x7000, i);
  stop = true;
  for (auto& reader : readers) reader.join();
  Check(back == 0 && of(0x7000) == 20000, "threads read a map that changes, and never an older one than before");
}

void Time() {
  constexpr uint32_t kPipelines = 30000, kUsed = 400, kBinds = 4000000;
  for (uint64_t h = 1; h <= kPipelines; ++h) g_map[h * 1008] = h;
  uint64_t sum[2] = {};
  const auto run = [&](auto&& of) {
    const auto start = std::chrono::steady_clock::now();
    for (uint32_t i = 0; i < kBinds; ++i) sum[0] += of(uint64_t{1 + (i * 7919u) % kUsed * 53u} * 1008);
    return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / kBinds;
  };
  const double map = run([](uint64_t handle) {
    std::shared_lock lock(g_mutex);
    return g_map.find(handle)->second;
  });
  std::swap(sum[0], sum[1]);
  const double kept = run([](uint64_t handle) { return Kept::Of(handle, [&] { return Ask(handle); }); });
  std::printf("a bind: %.1f ns from the map, %.1f ns from what is kept%s\n", map, kept,
              sum[0] == sum[1] ? "" : " (THE ANSWERS DIFFER)");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) {
    Time();
    return 0;
  }
  Objects();
  Maps();
  std::printf(g_failed == 0 ? "PASS\n" : "FAIL\n");
  return g_failed == 0 ? 0 : 1;
}
