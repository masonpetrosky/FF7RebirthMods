// SPDX-License-Identifier: MIT
// Exercise the production list operations with a small pool and known ranks.
RWByteAddressBuffer State : register(u0);
cbuffer Step : register(b0) { uint step; };
static const uint kHealthAt = 0, kHealthPoints = 0, kHealthPointLimit = 1;
static const uint kPointHeadsAt = 8, kPointPoolAt = 128, kPointStride = 24;
static const uint kPointCapacity = 2050, kBounceSlots = 2;
uint Hash(uint value) { return value; }
uint BounceFrame() { return 0; }

#include "indirect/point_proposals.hlsli"

[numthreads(64, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  if (step == 0) {
    if (id < 32) State.Store(id * 4, 0);
  } else if (step == 1) {
    // One chain at the traversal limit, one beyond it, one moving hit.
    if (id < kPointCapacity)
      OfferPoint(id < 1024 ? 0 : id < 2049 ? 1 : 2, id + 1, id + 1);
  } else if (step == 2) {
    if (id == 0) OfferPoint(2, 99, 99);
  } else if (step == 3 && id < 4) {
    uint wide;
    bool ok = ResolvePoint(id, 48 + id * 16, wide);
    State.Store(24 + id * 4, ok ? 1u : 0u);
  }
}
