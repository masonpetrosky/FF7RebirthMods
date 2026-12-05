// The characters' and props' instances of a scene (stage 2 build 3 (2); capture_scene.cpp, RecordScene), recorded at
// the sun's draw and filled when its list is submitted (Manager::FillScene): the table, in the scene's table region of
// an upload buffer, is written then, with the blocks of the draw ring (each list's character and prop instances) of
// the lists submitted with the scene's view before it. Slot i takes the scene's i-th such instance, or an inactive one
// (no BLAS: DXR leaves it out) where the table fills none; the TLAS is built over every slot.
// Build 51: an instance the same as another of the scene (its BLAS, transform, InstanceID and mask) is written
// inactive and counted. The game draws a prop in its base pass and again in each shadow pass that sees it, and each
// draw placed the prop's instances again (the bar's capture 8760 with its shadow passes: 165 of 963), so a ray near such
// a prop went through every copy. A character drawn more than once is taken once already (capture_draws.cpp).
// Build 52: the copies found by a hash table in group memory, one group for the scene's slots; build 51 compared each
// instance with every one before it, which took the scenes at the light draws from 0.22 to 0.36 ms a present in game
// (session 83). The copies being the same, whichever claims the table's entry first is kept.
// SPDX-License-Identifier: MIT

ByteAddressBuffer Table : register(t0);    // uint4 {blocks, instances, 0, 0}, then per block {ring first, count, slot first, 0}
ByteAddressBuffer Ring : register(t1);     // the draw ring: 64 bytes an instance
RWByteAddressBuffer Descs : register(u0);  // the scenes' instances: 64 bytes each
RWByteAddressBuffer Work : register(u1);   // at copies_at: the copies left out (0xFFFFFFFF: not counted)

cbuffer Constants : register(b0) {
  uint first;      // the scene's first character and prop slot (its region's first instance + its environment's)
  uint slots;      // how many
  uint copies_at;  // the counter's byte offset in Work, or 0xFFFFFFFF
};

static const uint kThreads = 1024;
static const uint kEntries = 8191;  // about twice kSceneDrawSlots: with `copies`, 32 KB, group memory's limit
static const uint kProbes = 64;     // past them (a table nearly full) an instance is kept: a copy costs, a loss shows

groupshared uint entries[kEntries];  // the ring index + 1 of the instance that claimed it, 0 free
groupshared uint copies;

uint Mix(uint h, uint v) {  // MurmurHash3's step
  v *= 0xcc9e2d51u;
  v = (v << 15) | (v >> 17);
  h ^= v * 0x1b873593u;
  h = (h << 13) | (h >> 19);
  return h * 5 + 0xe6546b64u;
}

// The same instance: BLAS (bytes 56-63, compared first), transform (0-47), InstanceID and mask (48-51).
bool Same(uint at, uint4 mine[4]) {
  return all(Ring.Load2(at + 56) == mine[3].zw) && all(Ring.Load4(at) == mine[0]) &&
         all(Ring.Load4(at + 16) == mine[1]) && all(Ring.Load4(at + 32) == mine[2]) && Ring.Load(at + 48) == mine[3].x;
}

// Whether another instance the same as the one at ring index r (`mine`) holds the table's entry for it; if none does,
// r claims it.
bool Taken(uint r, uint4 mine[4]) {
  uint h = Mix(Mix(0x9747b28cu, mine[3].z), mine[3].w);
  [unroll] for (uint k = 0; k < 3; ++k) h = Mix(Mix(Mix(Mix(h, mine[k].x), mine[k].y), mine[k].z), mine[k].w);
  h = Mix(h, mine[3].x);
  h ^= h >> 16;
  h *= 0x85ebca6bu;
  h ^= h >> 13;
  for (uint p = 0; p < kProbes; ++p) {
    uint held;
    InterlockedCompareExchange(entries[(h + p) % kEntries], 0, r + 1, held);
    if (held == 0) return false;
    if (Same((held - 1) * 64, mine)) return true;
  }
  return false;
}

// The ring index of the scene's i-th instance (i < the table's instances), or 0xFFFFFFFF where no block holds it: the
// last block starting at or before i (their slot firsts rise), by halves.
uint RingIndex(uint i, uint blocks) {
  uint lo = 0, hi = blocks;  // the block sought is below hi, at or above lo if any
  while (hi - lo > 1) {
    const uint mid = (lo + hi) / 2;
    if (Table.Load(16 + mid * 16 + 8) <= i) lo = mid; else hi = mid;
  }
  if (blocks == 0) return 0xFFFFFFFFu;
  const uint4 e = Table.Load4(16 + lo * 16);
  return i - e.z < e.y ? e.x + i - e.z : 0xFFFFFFFFu;  // e.z <= i < e.z + e.y (unsigned)
}

// Group 0 takes the table's instances; the others write the slots past them inactive (no BLAS: DXR leaves it out).
[numthreads(kThreads, 1, 1)] void Gather(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint2 head = Table.Load2(0);
  const uint filled = min(head.y, slots);
  if (group.x != 0) {
    const uint i = (group.x - 1) * kThreads + thread.x;
    if (i >= filled && i < slots) [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4((first + i) * 64 + 16 * k, 0);
    return;
  }
  for (uint e = thread.x; e < kEntries; e += kThreads) entries[e] = 0;
  if (thread.x == 0) copies = 0;
  GroupMemoryBarrierWithGroupSync();
  for (uint i = thread.x; i < filled; i += kThreads) {
    const uint at = (first + i) * 64;
    const uint r = RingIndex(i, head.x);
    uint4 mine[4] = {uint4(0, 0, 0, 0), uint4(0, 0, 0, 0), uint4(0, 0, 0, 0), uint4(0, 0, 0, 0)};  // inactive
    if (r != 0xFFFFFFFFu) {
      [unroll] for (uint k = 0; k < 4; ++k) mine[k] = Ring.Load4(r * 64 + 16 * k);
      // An active instance (a mask, a BLAS) the same as one already in the table: left out.
      if ((mine[3].x >> 24) != 0 && any(mine[3].zw != 0) && Taken(r, mine)) {
        InterlockedAdd(copies, 1);
        [unroll] for (uint k = 0; k < 4; ++k) mine[k] = uint4(0, 0, 0, 0);
      }
    }
    [unroll] for (uint k = 0; k < 4; ++k) Descs.Store4(at + 16 * k, mine[k]);
  }
  GroupMemoryBarrierWithGroupSync();
  if (thread.x == 0 && copies_at != 0xFFFFFFFFu) Work.InterlockedAdd(copies_at, copies);
}
