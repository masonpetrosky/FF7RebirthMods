// Rebuild priority, independent of GPU allocations and command lists.
// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <tuple>

namespace ff7rt::capture {
// Visible first. Within each set, retry and changed mips precede optional coarsening.
// Compare timestamps only within each class, preserving the full frame range.
constexpr auto RebuildOrder(bool drawn, bool retry, uint64_t changed, uint64_t coarser) {
  const bool optional = !retry && changed == 0;
  return std::tuple(!drawn, optional, optional ? coarser : changed);
}
}  // namespace ff7rt::capture
