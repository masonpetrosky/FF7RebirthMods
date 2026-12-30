// The bounce cache (docs/plan.md, "The indoor cost"; AMD's GI-1.0 world cache, NVIDIA's SHaRC): all the light
// arriving at the environment's surfaces, over pi (the sun's, the lamps' and what the surfaces around send on: until
// the Software-SER builds the last alone, the sun and the lamps traced at each hit), kept in cells of a hash table
// over the frames. A ray's hit on the environment where the cache holds light ends there with the cell's light and
// no ray to the sun or a lamp; where it holds none the hit claims a cell, which the next frames' updates fill, and
// takes the cascades' light meanwhile. The glossy rays of the path-traced mode do not read it at their first hit
// (GatherRayDirectSpec: a cell's light moves as its samples come in, and a reflection shows that as pulsing).
//   Cells: 2^k cm across from 1/32 of their distance from the camera (8 cm the least), apart by the normal's main axis
//   (6); a lookup jittered by up to half a cell along its surface, so their edges never show. Buckets of kBounceWays
//   slots by one hash of the cell, a slot's key a second (never 0, which marks a free slot).
//   Each frame (probes.hlsl): BounceList takes each live cell's last update as its light and lists it, a cell no ray
//   asked for in kBounceKeepFrames of the cache's clock (the frames our scene fits the view, counted by BounceBegin:
//   build 62; by the game's frame count, the pause menu's frames, which ask for nothing, emptied it) kept as it is,
//   unlisted, until a ray asks for it again (a look back finds its light: docs/plan.md, "Fresh history"), a new
//   cell in its full bucket takes its slot (the one unasked longest), or kBounceForgetFrames pass; on a frame our
//   scene does not fit it lists nothing. BounceUpdate takes the sun and the lamps at each listed cell's
//   point (drawn from first hits, then refreshed by one ray in 32: kBouncePointShare) and traces
//   one cosine ray from it, its hit with the cache's light there (the cascades where it has none:
//   further bounces come in through the cache), and mixes the sum into the cell's next light: a mean of up to
//   kBounceMaxSamples, of 32 while the light changes (bounce_watch.hlsli). The update's rays only read the cache: they
//   neither claim cells nor keep them (claiming, they spread it over every surface their rays reach, each new cell's
//   rays claiming more: 9367 filled the table, 521,655 cells).
//   At a camera cut that changes the lamps the cells they reach begin again. The game's cutscenes light each shot by
//   lamps of its own, and a mean over 32 frames went on giving the last shot's for a second: a wall of Kalm's inn glowed
//   with the key light of the shot before (2026-12-25). BounceBegin finds the count of the shots another, BounceList lets
//   those cells' light go, and BounceUpdate gives the listed ones theirs from kBounceAnewSamples rays at once; those
//   unlisted wait for a ray to ask.
// Included by probes_common.hlsli where BOUNCE_CACHE is set (the RR form's passes and the cache's own); in State,
// after the probes' states (probes.cpp makes it that much larger). bounce_flags (ProbeConstants) switches it on.
// SPDX-License-Identifier: MIT

static const uint kBounceWays = 8;  // kBounceSlots is in probes_shared.h
static const uint kBounceAt = kCascades * uint(kDims.x * kDims.y * kDims.z) * kStateBytes;
static const uint kBounceKeysAt = kBounceAt;                             // uint a slot: its key, 0 free
static const uint kBounceAskedAt = kBounceKeysAt + kBounceSlots * 4;     // uint: the frame a ray last asked for it
static const uint kBouncePointsAt = kBounceAskedAt + kBounceSlots * 4;   // float3 world point, uint normal (oct)
static const uint kBounceLightAt = kBouncePointsAt + kBounceSlots * 16;  // BouncePack's: the light, its samples
static const uint kBounceNextAt = kBounceLightAt + kBounceSlots * 8;     // the same: the update's, taken next frame
static const uint kBounceListAt = kBounceNextAt + kBounceSlots * 8;      // uint: the live slots, this frame
static const uint kBounceCountAt = kBounceListAt + kBounceSlots * 4;     // uint: their count
static const uint kBounceClockAt = kBounceCountAt + 4;                   // uint: the frames our scene fit, counted
static const uint kBounceShotAt = kBounceCountAt + 8;                    // uint: the count of the shots it is lit for
static const uint kBounceAnewAt = kBounceCountAt + 12;                   // uint: 1 in the first frame of another shot
static const uint kBounceEmissiveAt = kBounceCountAt + 16;               // half4: outgoing emissive nits, samples
static const uint kBounceWatchAt = kBounceEmissiveAt + kBounceSlots * 8;  // BounceWatchCode's (bounce_watch.hlsli)
static const uint kBounceOn = 1;                                         // bounce_flags
static const uint kBounceAgeByFrame = 2;  // bounce_flags (tests): the clock the game's frame count (build 61's rule)
static const uint kBounceMissCascades = 4;  // bounce_flags (tests): a miss takes the cascades (the build before's way)
static const uint kBounceForgetSoon = 8;  // bounce_flags (tests): a cell unasked kBounceKeepFrames freed (the same)
static const uint kBounceUpdateMissCascades = 16;  // bounce_flags (tests): the update's misses alone the cascades'
static const uint kBounceHopNoLamps = 64;          // bounce_flags (tests): the update's hop without the lamps
static const uint kBounceShortMean = 8192;  // bounce_flags (tests, bounce_test 2048): a cell's light the mean of 32 frames
static const uint kBouncePointFixed = 256;  // bounce_flags (tests, bounce_test 64): a cell's point its first ray's
// The share of the rays asking for a cell that make their hit its point (BounceLight).
static const float kBouncePointShare = 1.0 / 32;
static const float kBounceMaxSamples = 1024;
static const uint kBounceAnewSamples = 4;  // rays a cell where a cut has it begin again (2 save 0.4 ms, 8 cost 1.3)
static const uint kBounceKeepFrames = 64;
static const uint kBounceForgetFrames = 4096;  // (under the 16-bit clock's turn)

bool BounceCacheOn() { return (bounce_flags & kBounceOn) != 0; }
uint BounceFrame() { return rays_and_frame >> 16; }  // the game's frame (16 bits): the update rays' seed
// The cache's clock (16 bits), by which its cells age: the frames our scene fit (BounceBegin's count).
uint BounceClock() {
  return ((bounce_flags & kBounceAgeByFrame) != 0 ? BounceFrame() : State.Load(kBounceClockAt)) & 0xFFFFu;
}

// The health block also owns the allocator. BounceBegin resets its count,
// then BounceList consumes the old chains before any new allocation.
static const uint kPointRanksAt = kEyeAt + kEyeBytes;
static const uint kPointHeadsAt = kPointRanksAt + kBounceSlots * 4;
static const uint kMovingSnapshotAt = kPointHeadsAt + (kBounceSlots + kMovingSlots) * 4;
static const uint kPointPoolAt = kMovingSnapshotAt + kMovingSlots * 8;

uint BounceOct(float3 n) {
  n /= abs(n.x) + abs(n.y) + abs(n.z);
  float2 e = n.xy;
  if (n.z < 0) e = (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);
  const uint2 q = uint2(round(clamp(e, -1, 1) * 32767 + 32767));
  return q.x | (q.y << 16);
}

float3 BounceUnoct(uint u) {
  const float2 e = (float2(u & 0xFFFFu, u >> 16) - 32767) / 32767;
  float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
  const float t = saturate(-n.z);
  n.x += n.x >= 0 ? -t : t;
  n.y += n.y >= 0 ? -t : t;
  return normalize(n);
}

// A cell's light: three halves (rgb), then its samples in 6 bits (63: so many or more) and in 10 the share of it
// that is not the day's (probes_common.hlsli, FreeCode). `dither`, 0 to 1: a mean's small steps are less than the
// code's, and rounded all one way they would not count.
static const uint kBounceFreeSteps = 1023;
float4 BounceUnpack(uint2 h, out float free) {
  free = FreeShare(h.y >> 22, kBounceFreeSteps);
  return float4(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y), float((h.y >> 16) & 63u));
}

// `x` as the half under or over it, by `u` (0 to 1), so that its mean is `x`.
uint HalfOf(float x, float u) { return f32tof16(asfloat((asuint(max(x, 0.0)) + uint(u * 8192.0)) & ~8191u)); }

uint2 BouncePack(float4 v, float free, float dither) {
  uint code = 0;
  if (free > 0) {
    const float x = (log2(free / max(1 - free, 1e-9)) - kFreeFrom) / kFreeStops * kBounceFreeSteps;
    code = uint(clamp(floor(x + dither), 1.0, float(kBounceFreeSteps)));
  }
  const float other = frac(dither * 4096);
  return uint2(HalfOf(v.r, other) | (HalfOf(v.g, other) << 16),
               HalfOf(v.b, other) | (min(uint(v.a), 63u) << 16) | (code << 22));
}

float BounceCellSize(float distance) {
  return exp2(max(3.0, ceil(log2(max(distance * (1.0 / 32), 1.0)))));
}

// The key of the cell holding `world` (cm, its distance from the camera `distance`) on a surface facing `normal`,
// moved along that surface by `jitter` (0-1 each way) of a cell; its bucket.
uint BounceKey(float3 world, float3 normal, float distance, float2 jitter, out uint bucket) {
  const float level = max(3.0, ceil(log2(max(distance * (1.0 / 32), 1.0))));
  const float size = exp2(level);
  float3 t, b;
  Basis(normal, t, b);
  const int3 cell = int3(floor((world + (t * (jitter.x - 0.5) + b * (jitter.y - 0.5)) * size) / size));
  const float3 a = abs(normal);
  const uint axis = a.x >= a.y && a.x >= a.z ? (normal.x < 0 ? 1u : 0u)
                  : a.y >= a.z               ? (normal.y < 0 ? 3u : 2u)
                                             : (normal.z < 0 ? 5u : 4u);
  const uint h = Hash(asuint(cell.x) ^ Hash(asuint(cell.y) ^ Hash(asuint(cell.z) ^ Hash(uint(level) | (axis << 8)))));
  bucket = h % (kBounceSlots / kBounceWays);
  return Hash(h ^ 0x9E3779B9u) | 1u;
}

// The slot holding `key` in `bucket`, else a free one claimed for it there (its point and normal stored; its light
// already 0, as BounceList and BounceClear leave a free slot), else ~0 (the bucket full). `found`: it was there.
uint BounceSlot(uint bucket, uint key, float3 world, float3 normal, out bool found) {
  const uint first = bucket * kBounceWays;
  const uint4 a = State.Load4(kBounceKeysAt + first * 4), b = State.Load4(kBounceKeysAt + first * 4 + 16);
  found = true;
  [unroll] for (uint i = 0; i < 4; ++i) {
    if (a[i] == key) return first + i;
    if (b[i] == key) return first + 4 + i;
  }
  found = false;
  for (uint j = 0; j < kBounceWays; ++j) {
    const uint at = kBounceKeysAt + (first + j) * 4;
    uint held;
    State.InterlockedCompareExchange(at, 0, key, held);
    if (held == 0) {
      State.Store4(kBouncePointsAt + (first + j) * 16, uint4(asuint(world), BounceOct(normal)));
      State.Store(kBounceAskedAt + (first + j) * 4, BounceClock());
      return first + j;
    }
    if (held == key) return first + j;  // another ray claimed it just now
  }
  // The bucket full: the cell unasked longest, if past kBounceKeepFrames (kept, unlisted), gives its slot.
  const uint clock = BounceClock();
  // (Unrolled: its key taken by a constant index a way; an index by a variable put the keys in local memory, the
  // lookups' too.)
  uint stalest = ~0u, longest = kBounceKeepFrames, was = 0;
  [unroll] for (uint k = 0; k < kBounceWays; ++k) {
    const uint idle = (clock - State.Load(kBounceAskedAt + (first + k) * 4)) & 0xFFFFu;
    if (idle > longest) {
      longest = idle;
      stalest = k;
      was = k < 4 ? a[k] : b[k - 4];
    }
  }
  if (stalest == ~0u) return ~0u;
  // Its light emptied before its key changes: a ray that finds the new key in this pass finds no light yet (a miss),
  // never the old cell's (somewhere else: its bucket is its hash's). A ray asking for the old cell meanwhile finds
  // none either, as it would once the slot is given.
  State.Store2(kBounceLightAt + (first + stalest) * 8, uint2(0, 0));
  State.Store2(kBounceNextAt + (first + stalest) * 8, uint2(0, 0));
  State.Store2(kBounceEmissiveAt + (first + stalest) * 8, uint2(0, 0));
  DeviceMemoryBarrier();
  uint held;
  State.InterlockedCompareExchange(kBounceKeysAt + (first + stalest) * 4, was, key, held);
  if (held == key) return first + stalest;  // another ray took it for the same cell just now
  if (held != was) return ~0u;
  State.Store4(kBouncePointsAt + (first + stalest) * 16, uint4(asuint(world), BounceOct(normal)));
  State.Store(kBounceAskedAt + (first + stalest) * 4, clock);
  return first + stalest;
}

// Competing writes to a four-word point can mix coordinates from different
// hits. Queue complete hits, then choose one after the dispatch barrier. Zero
// terminates a chain. If the pool fills the cell keeps its valid prior point.
uint PointRank(uint4 hit, uint seed) {
  return Hash(seed ^ hit.x ^ Hash(hit.y ^ Hash(hit.z ^ Hash(hit.w))));
}

void OfferPoint(uint slot, uint4 hit, uint detail) {
  const uint lanes = WaveActiveCountBits(true);
  uint base = 0;
  if (WaveIsFirstLane()) State.InterlockedAdd(kHealthAt + kHealthPoints * 4, lanes, base);
  const uint index = WaveReadLaneFirst(base) + WavePrefixCountBits(true);
  if (index >= kPointCapacity) return;
  uint previous;
  State.InterlockedExchange(kPointHeadsAt + slot * 4, index + 1, previous);
  const uint at = kPointPoolAt + index * kPointStride;
  State.Store4(at, hit);
  State.Store2(at + 16, uint2(previous, detail));
}

// Use the same order-independent draw for a given set of candidate hits.
// Keep a complete point with its own normal, including on a hash tie.
uint ResolvePoint(uint slot, uint output_at) {
  uint link = State.Load(kPointHeadsAt + slot * 4);
  if (link == 0) return ~0u;
  uint wide = ~0u;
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
  if (link != 0) State.InterlockedAdd(kHealthAt + kHealthPointLimit * 4, 1u);
  State.Store4(output_at, best);
  return wide;
}

// Unpacks kBounceEmissiveAt (half3 rgb + uint16 frame tag; tag == 0 means no emissive in this cell).
float3 BounceUnpackEmissive(uint2 raw) {
  return (raw.y >> 16) != 0u ? float3(f16tof32(raw.x), f16tof32(raw.x >> 16), f16tof32(raw.y)) : 0;
}

uint2 BouncePackEmissive(float3 rgb, uint tag16) {
  return uint2(f32tof16(rgb.r) | (f32tof16(rgb.g) << 16), f32tof16(rgb.b) | ((tag16 & 0xFFFFu) << 16));
}

// Read-only emissive lookup for sharp reflections & water (no cell claims, no asked-clock writes).
float3 BounceEmissiveReadOnly(float3 hit, float3 normal, inout uint state) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 world = hit - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float2 jitter = float2(Random(state), Random(state));
  uint bucket;
  const uint key = BounceKey(world, normal, length(hit - camera), jitter, bucket);
  const uint first = bucket * kBounceWays;
  const uint4 a = State.Load4(kBounceKeysAt + first * 4), b = State.Load4(kBounceKeysAt + first * 4 + 16);
  uint slot = ~0u;
  [unroll] for (uint i = 0; i < 4; ++i) {
    if (a[i] == key) slot = first + i;
    if (b[i] == key) slot = first + 4 + i;
  }
  if (slot == ~0u) return 0;
  return BounceUnpackEmissive(State.Load2(kBounceEmissiveAt + slot * 8));
}

// The cache's light at a ray's hit on the environment (`hit` translated world, its `normal`): true where its cell holds
// converged incoming irradiance (`light`), which marks the cell asked for this frame; false where it holds none yet
// (the cell claimed for the update). `emissive` always receives any injected outgoing emissive radiance on a found cell.
// g_day: the day's share of the light.
// Without `claim` (the update's own rays always) the cell is only read: none claimed, none marked asked.
bool BounceLight(float3 hit, float3 normal, inout uint state, out float3 light, out float3 emissive,
                 bool claim = true) {
  light = 0;
  emissive = 0;
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 world = hit - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float2 jitter = float2(Random(state), Random(state));
  uint bucket;
  const uint key = BounceKey(world, normal, length(hit - camera), jitter, bucket);
  uint slot = ~0u;
#if !BOUNCE_UPDATE
  if (claim) {
    bool found;
    // Advance the ray's stream independently of who won the first claim.
    const bool refresh = (bounce_flags & kBouncePointFixed) == 0 && Random(state) < kBouncePointShare;
    slot = BounceSlot(bucket, key, world, normal, found);
    if (slot == ~0u) return false;
    if ((bounce_flags & kBouncePointFixed) == 0 && (refresh || (State.Load(kBounceLightAt + slot * 8 + 4) & 0x3F0000u) == 0)) {
      // Discard contenders already beaten at the time of the offer. On a
      // cold cache thousands of pixels can ask for the same surface. Keep
      // ties for ResolvePoint and carry the rank across the frame boundary.
      const uint4 candidate = uint4(asuint(world), BounceOct(normal));
      const uint rank = PointRank(candidate, Hash(BounceFrame()));
      uint previous;
      State.InterlockedMax(kPointRanksAt + slot * 4, rank, previous);
      if (rank >= previous) OfferPoint(slot, candidate, rank);
    }
    if (!found) return false;
    const uint clock = BounceClock();
    if (State.Load(kBounceAskedAt + slot * 4) != clock) State.Store(kBounceAskedAt + slot * 4, clock);
  } else
#endif
  {
    // The cell if it is there, nothing claimed or kept.
    const uint first = bucket * kBounceWays;
    const uint4 a = State.Load4(kBounceKeysAt + first * 4), b = State.Load4(kBounceKeysAt + first * 4 + 16);
    [unroll] for (uint i = 0; i < 4; ++i) {
      if (a[i] == key) slot = first + i;
      if (b[i] == key) slot = first + 4 + i;
    }
    if (slot == ~0u) return false;
  }
  emissive = BounceUnpackEmissive(State.Load2(kBounceEmissiveAt + slot * 8));
  float free;
  float4 v = BounceUnpack(State.Load2(kBounceLightAt + slot * 8), free);
#if !BOUNCE_UPDATE
  // First light is available to shading after the update's UAV barrier. During
  // the update all rays see the same prior snapshot, including empty cells.
  if (!(v.w > 0)) v = BounceUnpack(State.Load2(kBounceNextAt + slot * 8), free);
#endif
  if (!(v.w > 0)) return false;
  light = v.rgb;
  g_day = 1 - free;
  return true;
}

