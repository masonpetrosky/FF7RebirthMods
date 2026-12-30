// Rebuild priority, independent of GPU allocations and command lists.
// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <optional>
#include <tuple>

namespace ff7rt::capture {
// Visible first. Within each set, retry and changed mips precede optional coarsening.
// Compare timestamps only within each class, preserving the full frame range.
constexpr auto RebuildOrder(bool drawn, bool retry, uint64_t changed, uint64_t coarser) {
  const bool optional = !retry && changed == 0;
  return std::tuple(!drawn, optional, optional ? coarser : changed);
}

// New shapes compete for the first build, which may exceed the triangle limit.
// Preserve capture order for ties and for all maintenance work.
constexpr auto CharacterOrder(bool changed, uint32_t triangles, uint32_t item) {
  return std::tuple(!changed, changed ? UINT32_MAX - triangles : 0u, item);
}

enum class DrawWork : uint8_t { kKeep, kBuild, kRefit, kWait };

// Character and section tables have independent key spaces.
enum class ShapeKind : uint8_t { kCharacter, kSection };
using DrawKey = std::tuple<uint64_t, ShapeKind>;

// A later list cannot reorder earlier work. Reserve at most every other
// frame's first build. Rotate by stable shape key across waiting lists.
class FirstBuild {
 public:
  void Request(DrawKey key) {
    if (owner_) return;
    if (!next_ || std::tuple(key <= cursor_, key) < std::tuple(*next_ <= cursor_, *next_)) next_ = key;
  }
  void Advance() {
    owner_ = next_;
    next_.reset();
    if (owner_) cursor_ = *owner_;
  }
  bool Reserved(uint32_t builds, std::optional<DrawKey> key = {}) const { return !builds && owner_ && owner_ != key; }

 private:
  std::optional<DrawKey> owner_, next_;
  DrawKey cursor_{};
};

struct DrawBudget {
  uint32_t builds, max_builds;
  uint64_t triangles, max_triangles;

  constexpr DrawWork Choose(uint32_t count, bool prior, bool changed, bool due, bool skinned,
                            bool reserved = false) const {
    const auto reuse = skinned ? DrawWork::kRefit : DrawWork::kKeep;
    if (prior) return reuse;  // Another list owns the pending build.
    if (reserved) return changed ? DrawWork::kWait : reuse;
    const bool fits = builds < max_builds && triangles <= max_triangles && count <= max_triangles - triangles;
    if (changed) return fits || !builds ? DrawWork::kBuild : DrawWork::kWait;
    return due && fits ? DrawWork::kBuild : reuse;
  }

  DrawWork Schedule(FirstBuild& first, DrawKey key, uint32_t count, bool prior, bool changed, bool due,
                    bool skinned) const {
    const auto work = Choose(count, prior, changed, due, skinned, first.Reserved(builds, key));
    if (work == DrawWork::kWait) first.Request(key);
    return work;
  }
};
}  // namespace ff7rt::capture
