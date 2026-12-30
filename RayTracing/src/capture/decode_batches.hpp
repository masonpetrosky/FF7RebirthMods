// Work offered to the base pass and to shadow mesh passes with and without UVs.
// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

#include "capture/survey.hpp"

namespace ff7rt::capture {

// Plan once per present. The culling passes must guard exactly the decodes
// which the subsequent lists may record. Keep just tickets and fingerprints
// across list boundaries. A missing size readback never admits another ticket.
struct DecodeBatches {
  enum Source { kBase, kShadow, kShadowNoUv, kCount };
  struct Entry {
    uint64_t fingerprint;
    uint32_t ticket;
  };
  std::vector<Entry> batch[kCount];

  void Clear() {
    for (auto& entries : batch) entries.clear();
  }

  // A periodic survey finds returning groups even with no requests. Groups
  // seen only by culling can otherwise occupy all 32 entries indefinitely.
  // Keep the non-periodic test path able to discover a first match.
  static bool Recent(uint64_t frame, uint64_t seen, uint32_t period, uint64_t readback) {
    return !period || (seen && frame - seen <= period + readback);
  }

  void Offer(Entry entry, bool base, bool shadow, bool needs_uv) {
    if (base) batch[kBase].push_back(entry);
    if (shadow) {
      batch[kShadow].push_back(entry);
      if (!needs_uv) batch[kShadowNoUv].push_back(entry);
    }
  }

  void Select(uint64_t frame) {
    for (auto& entries : batch) {
      if (entries.size() <= survey::kMaxRequests) continue;
      // A busy view can have more visible groups than a dispatch can
      // take. Rotate the window even if a pending request never matches.
      std::rotate(entries.begin(), entries.begin() + (frame % entries.size()), entries.end());
      entries.resize(survey::kMaxRequests);
    }
  }
};

}  // namespace ff7rt::capture
