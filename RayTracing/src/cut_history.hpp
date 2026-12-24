// Recent resident-mip decisions for ONE active group generation. No GPU addresses,
// streamed pool contents or decode tickets survive here.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>

namespace ff7rt::capture {

struct CutHistory {
  enum class Match : uint8_t { kUnknown, kSame, kCoarser };

  // The set most recently acted on, which may have required no copy. Never
  // substitute this for the hash of the actual copy in a decode or a watch.
  uint64_t considered = 0;

  void Reset(uint64_t mips, bool verified) {
    *this = {};
    Note(mips, Match::kSame, verified);
  }

  void Note(uint64_t mips, Match match, bool verified) {
    considered = mips;
    if (!verified) return;
    for (auto& e : known) {
      if (e.relation != Match::kUnknown && e.mips == mips) {
        e.relation = match;
        return;
      }
    }
    known[next++ % kCapacity] = {mips, match};
  }

  // Resolve only a transition. Repeating the same coarser selection must
  // still reach the regular time and memory checks in PlanRebuilds.
  Match Revisit(uint64_t mips, bool coarsening_enabled, bool retry = false) {
    if (!retry && mips == considered) return Match::kUnknown;
    for (auto e : known) {
      if (e.relation == Match::kUnknown || e.mips != mips) continue;
      if (e.relation == Match::kCoarser && !coarsening_enabled) break;
      considered = mips;
      return e.relation;
    }
    return Match::kUnknown;
  }

  // A group can oscillate between its current table and one which changes
  // before every decode. Retain the failed table even when the game returns
  // to the active cut. Give that table two survey intervals to settle.
  // A new table, a UV upgrade or a new generation can proceed immediately.
  void Rejected(uint64_t mips, uint64_t frame) {
    failed = mips;
    rejected_at = frame;
  }

  bool Settling(uint64_t mips, uint64_t frame, uint64_t changed) const {
    return rejected_at && mips == failed && frame - rejected_at < 180 && frame - changed < 12;
  }

 private:
  struct Entry {
    uint64_t mips;
    Match relation;
  };
  static constexpr uint32_t kCapacity = 8;
  Entry known[kCapacity] = {};
  uint32_t next = 0;
  uint64_t failed = 0, rejected_at = 0;
};

}  // namespace ff7rt::capture
