// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cstdint>

namespace ff7rt::capture {

// The room for the scene's triangles and for its acceleration structures, in MiB, by the video memory the card has of
// its own (`card_mb`), where the INI leaves them to us (SoupMB, BlasMB 0). Of a smaller scene goes first what has been
// out of view the longest (MemoryShort). docs/recon.md, "What our scene takes of the video memory".
struct SceneMemory {
  uint32_t soup_mb = 512, blas_mb = 768;
};
constexpr SceneMemory SceneMemoryFor(uint64_t card_mb) {
  if (card_mb >= 14000) return {512, 768};
  if (card_mb >= 11000) return {384, 512};
  return {256, 384};
}
static_assert(SceneMemoryFor(15922).blas_mb == 768 && SceneMemoryFor(11994).blas_mb == 512 &&
              SceneMemoryFor(8188).blas_mb == 384);  // cards of 16, 12 and 8 GB as DXGI names them

constexpr SceneMemory ResolveSceneMemory(uint64_t card_mb, SceneMemory requested) {
  const auto fits = card_mb ? SceneMemoryFor(card_mb) : SceneMemory{};
  return {requested.soup_mb ? std::max(requested.soup_mb, 16u) : fits.soup_mb,
          requested.blas_mb ? std::max(requested.blas_mb, 16u) : fits.blas_mb};
}

}  // namespace ff7rt::capture
