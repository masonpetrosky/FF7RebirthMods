// FlatTable (src/flat_table.hpp) against std::unordered_map: random inserts, increments, erases and clears, with keys
// that collide in their low bits and keys that differ only in their high bits, and a generation count wrapped.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <random>
#include <unordered_map>

#include "flat_table.hpp"

int main() {
  std::mt19937_64 random(20261115);
  ff7rt::FlatTable table;
  std::unordered_map<uint64_t, uint32_t> reference;
  uint64_t wrong = 0, operations = 0;
  const auto key = [&]() -> uint64_t {
    switch (random() % 4) {
      case 0: return random() % 64;                                // small keys: many collisions
      case 1: return (random() % 64) << 56;                        // high bits only
      case 2: return 0x5EC7000000000000ull | (random() % 2000);    // the tests' section ids
      default: return random();
    }
  };
  for (int round = 0; round < 200; ++round) {
    const int steps = static_cast<int>(random() % 5000);
    for (int i = 0; i < steps; ++i, ++operations) {
      const uint64_t k = key();
      switch (random() % 5) {
        case 0:
        case 1: {
          const uint32_t before = table[k]++;
          const uint32_t expected = reference[k]++;
          wrong += before != expected;
          break;
        }
        case 2:
          wrong += table.Insert(k) != (reference.find(k) == reference.end());
          reference.emplace(k, 0);
          break;
        case 3:
          table.Erase(k);
          reference.erase(k);
          break;
        default:
          wrong += table.Contains(k) != (reference.find(k) != reference.end());
          break;
      }
    }
    wrong += table.size() != reference.size();
    for (const auto& [k, v] : reference) wrong += !table.Contains(k) || table[k] != v;
    if (random() % 3 == 0) {
      table.Clear();
      reference.clear();
      wrong += table.size() != 0;
    }
  }
  // The generation count wrapping: every key gone after it, as after any Clear.
  ff7rt::FlatTable wrapping;
  for (uint64_t k = 0; k < 100; ++k) wrapping[k] = 7;
  for (uint64_t i = 0; i < (1ull << 32) - 1; ++i) wrapping.Clear();
  for (uint64_t k = 0; k < 100; ++k) wrong += wrapping.Contains(k);
  wrapping[5] = 1;
  wrong += !wrapping.Contains(5) || wrapping.size() != 1;
  std::printf("%llu operations against std::unordered_map, %llu wrong\n%s\n",
              static_cast<unsigned long long>(operations), static_cast<unsigned long long>(wrong),
              wrong == 0 ? "PASS" : "FAIL");
  return wrong == 0 ? 0 : 1;
}
