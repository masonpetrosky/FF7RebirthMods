// SPDX-License-Identifier: MIT
#include "sampler_stats.hpp"

#include <cstdio>
#include <thread>

int main() {
  using namespace anisotropic;
  SamplerStats stats;
  stats.Attach();
  stats.Attach();
  SamplerKey key{};
  for (uint32_t i = 0; i < SamplerStats::kLimit; ++i) {
    key.filter = i;
    if (!stats.Record(key)) return 1;
  }
  const auto first = stats.Read();
  if (first != stats.Read() || first->descriptions.size() != SamplerStats::kLimit) return 2;
  auto record = [&](uint32_t base) {
    auto other = key;
    for (uint32_t i = 0; i < 5000; ++i) {
      other.filter = base + i;
      stats.Record(key);
      stats.Record(other);
    }
  };
  std::thread thread(record, 10000);
  record(20000);
  thread.join();
  if (stats.Detach() || first->omitted || first->descriptions.at(key) != 1) return 3;
  const auto current = stats.Read();
  if (current->omitted != 10000 || current->descriptions.at(key) != 10001 ||
      current->descriptions.size() != SamplerStats::kLimit)
    return 4;
  if (!stats.Detach() || stats.Read()->omitted || !stats.Read()->descriptions.empty()) return 5;
  stats.Attach();
  if (!stats.Record(key) || !stats.Detach()) return 6;
  std::puts("sampler_stats_test: all passed");
}
