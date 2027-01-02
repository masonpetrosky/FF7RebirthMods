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

  constexpr bool Fits(uint64_t count) const {
    return builds < max_builds && triangles <= max_triangles && count <= max_triangles - triangles;
  }

  constexpr DrawWork Choose(uint32_t count, bool prior, bool changed, bool due, bool skinned,
                            bool reserved = false) const {
    const auto reuse = skinned ? DrawWork::kRefit : DrawWork::kKeep;
    if (prior) return reuse;  // Another list owns the pending build.
    if (reserved) return changed ? DrawWork::kWait : reuse;
    const bool fits = Fits(count);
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

// Shared by command lists in one present. Only successful builds spend the
// budget. A waiting draw or prefab can reserve the following present.
class FrameBuildSchedule {
 public:
  explicit FrameBuildSchedule(uint32_t builds = 0, uint64_t triangles = 0) : budget_{0, builds, 0, triangles} {}

  DrawWork Plan(DrawKey key, uint32_t count, bool prior, bool changed, bool due, bool skinned) {
    auto draw = budget_;
    if (changed && cut_limit_ > draw.max_builds) draw.max_builds = cut_limit_;
    return draw.Schedule(first_, key, count, prior, changed, due, skinned);
  }

  // On the first present of a shot, allow more new shapes before the first light.
  // Maintenance and environment builds still use the ordinary shared budget.
  void NoteShot(uint32_t limit) { cut_limit_ = limit; }
  void NoteLighting() { lighting_ = true; }
  bool CheckEnvironment(bool scene) {
    if (first_.Reserved(budget_.builds)) {
      if (environment_first_) next_environment_ = true;
      return false;
    }
    if (lit_last_ && !lighting_ && !environment_first_ && scene) return false;
    // If a light batch spent the budget, look for any waiting prefab before
    // asking for a turn. Empty lists must never steal a turn.
    return Fits(0) || (lighting_ && !environment_built_ && !next_environment_);
  }
  bool CanBuildEnvironment(uint64_t triangles) {
    if (Fits(triangles)) return true;
    if (lighting_ && !environment_built_) next_environment_ = true;
    return false;
  }
  void RecordDraw(uint32_t count) { Spend(count); }
  void RecordEnvironment(uint64_t count) {
    Spend(count);
    environment_built_ = true;
  }
  void Advance() {
    if (budget_.builds > peak_) peak_ = budget_.builds;
    budget_.builds = 0;
    budget_.triangles = 0;
    cut_limit_ = 0;
    first_.Advance();
    lit_last_ = lighting_;
    environment_first_ = next_environment_;
    lighting_ = environment_built_ = next_environment_ = false;
  }
  uint32_t Peak() const { return peak_; }
  void ResetPeak() { peak_ = 0; }

 private:
  bool Fits(uint64_t count) const { return !budget_.builds || budget_.Fits(count); }
  void Spend(uint64_t count) {
    ++budget_.builds;
    budget_.triangles += count;
  }
  DrawBudget budget_;
  FirstBuild first_;
  uint32_t peak_ = 0, cut_limit_ = 0;
  bool lighting_ = false, lit_last_ = false, environment_built_ = false, environment_first_ = false,
       next_environment_ = false;
};
}  // namespace ff7rt::capture
