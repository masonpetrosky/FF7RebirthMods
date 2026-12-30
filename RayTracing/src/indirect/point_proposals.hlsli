// SPDX-License-Identifier: MIT
// Competing writes to a four-word point can mix coordinates from different
// hits. Queue complete hits, then choose one after the dispatch barrier. Zero
// terminates a chain. Reject incomplete chains instead of ranking a partial set.
uint PointRank(uint4 hit, uint seed) {
  return Hash(seed ^ hit.x ^ Hash(hit.y ^ Hash(hit.z ^ Hash(hit.w))));
}

void OfferPoint(uint slot, uint4 hit, uint detail) {
  const uint lanes = WaveActiveCountBits(true);
  uint base = 0;
  if (WaveIsFirstLane()) State.InterlockedAdd(kHealthAt + kHealthPoints * 4, lanes, base);
  const uint index = WaveReadLaneFirst(base) + WavePrefixCountBits(true);
  if (index >= kPointCapacity) {
    // A delayed writer can still exchange the head. Its saved link then
    // carries this out-of-range sentinel into the chain.
    State.InterlockedOr(kPointHeadsAt + slot * 4, 0x80000000u);
    return;
  }
  uint previous;
  State.InterlockedExchange(kPointHeadsAt + slot * 4, index + 1, previous);
  const uint at = kPointPoolAt + index * kPointStride;
  State.Store4(at, hit);
  State.Store2(at + 16, uint2(previous, detail));
}

// Use the same order-independent draw for a given set of candidate hits.
// Keep a complete point with its own normal, including on a hash tie.
bool ResolvePoint(uint slot, uint output_at, out uint wide) {
  uint link = State.Load(kPointHeadsAt + slot * 4);
  wide = ~0u;
  if (link == 0) return true;
  State.Store(kPointHeadsAt + slot * 4, 0);
  uint4 best = 0;
  uint score = 0;
  const uint seed = Hash(BounceFrame());
  [loop] for (uint steps = 0; steps < 1024 && link != 0 && link <= kPointCapacity; ++steps) {
    const uint at = kPointPoolAt + (link - 1) * kPointStride;
    const uint4 hit = State.Load4(at);
    const uint detail = State.Load(at + 20);
    const uint rank = slot < kBounceSlots ? detail : PointRank(hit, seed);
    const bool later = hit.x != best.x ? hit.x > best.x : hit.y != best.y ? hit.y > best.y :
                       hit.z != best.z ? hit.z > best.z : hit.w > best.w;
    if (rank > score || (rank == score && later)) {
      best = hit;
      score = rank;
      wide = detail;
    }
    link = State.Load(at + 16);
  }
  if (link != 0) {
    State.InterlockedAdd(kHealthAt + kHealthPointLimit * 4, 1u);
    return false;
  }
  State.Store4(output_at, best);
  return true;
}
