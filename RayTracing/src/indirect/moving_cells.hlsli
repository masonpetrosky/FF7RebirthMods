// The light on what moves (docs/recon.md, "The light on what moves"): at a ray's hit on a character, a prop or the set
// of a ride, all the light arriving there, over pi (the sun's, the lamps' and a bounce more), kept in cells that go with
// the thing. Neither the bounce cache nor the probes know anything of what moves, so each such hit used to pay for
// itself: a ray to the sun, one to a lamp and one on. In the flying cabin of Chapter 12 every ray of two million pixels
// meets such a thing, in some 130,000 cells.
//   Cells: in the thing's own space (the ray's in it: a character's or a cabin's component, whatever way it goes), 2^k of
//   its units, k by 1/32 of the distance from the camera as the bounce cache's and kMovingLeast cm at the least; where the
//   ray was shorter than that by its length, down to a quarter. Close hits on people can go two levels finer still.
//   Apart by 24 directions of the side they are seen from (HitNormal's, a moving thing's normal here), jittered as
//   the bounce cache's are. (By six the light was twice as far from the hits' own rays'; by cells of 8 cm in place of 32 no
//   nearer.) A thing is known by its mesh record, its own for as long as our scene has it; the props of one record, which
//   may be several, by the metre they stand in as well. Another shot or another light (`responsive`) are other cells.
//   Each frame: the first ray lists the cell. Misses and one hit in 16 also ask for a cell four times as wide. Of all
//   the rays that ask, one drawn by lot gives the cell its point (the first alone gave the cabin's light a tenth less, the
//   last 5% more: they are the picture's top and bottom); there MovingUpdate (probes.hlsl), after the pixels' passes and
//   still in their scene, takes the light with kMovingRays rays of each kind, as the hit itself would
//   (GatherRaySharcFast's own_rays), into the cell's mean of kMovingSamples; the next frame's rays read it. Where a ray
//   from a cell meets something that moves it takes the light the cells there have (MovingKept), and so the light goes on
//   from wall to wall of a cabin. A cell that has none yet, or that nobody asked for in kMovingKeep frames, begins with the
//   wide one's. Only where that has none either, on a thing first seen, the ray pays as before. (While some did in every
//   frame, one of a wave's 32 was enough to keep it waiting: a tenth of the pass in the cabin.)
//   At a cut to a moving set, the first direction of half the queued pixels asks for cells before the full pass.
//   Those entries are a prefix of the same list. They get eight paths each with the longer continuation of a cold
//   hit, readable by this frame and the next. The ordinary update lights only entries appended after that prefix.
// Included by probes_common.hlsli where MOVING_CELLS is set; in State, after the asked probes (probes.hpp, kMovingAt).
// SPDX-License-Identifier: MIT

static const uint kMovingWays = 8;  // kMovingSlots is in probes_shared.h
static const uint kMovingAt = kAskedListAt + kAskedMost * 4;
static const uint kMovingCountAt = kMovingAt;                            // uint: the cells listed this frame
static const uint kMovingPrimedAt = kMovingAt + 4;  // the first entries in this list that have light already
static const uint kMovingKeysAt = kMovingAt + 16;                        // uint a slot: its key, 0 free
static const uint kMovingAskedAt = kMovingKeysAt + kMovingSlots * 4;     // uint: the clock it was last asked for, a lot
static const uint kMovingPointsAt = kMovingAskedAt + kMovingSlots * 4;   // float3 this frame's hit, uint MovingSide's
static const uint kMovingLightAt = kMovingPointsAt + kMovingSlots * 16;  // BouncePack's: the light, its samples
static const uint kMovingListAt = kMovingLightAt + kMovingSlots * 8;     // uint: the slots listed this frame
// bounce_flags (tests, bounce_test 1024): the cells' reference. Every hit pays for itself, and so do those its ray meets
// from there on, up to this many in a row.
static const uint kMovingOff = 4096, kMovingBounces = 6;
static const uint kMovingFirst = 4;  // and in play, where the first of them has no cell's light yet
#ifndef MOVING_LEAST
#define MOVING_LEAST 32.0
#endif
#ifndef MOVING_FINER
#define MOVING_FINER 2.0
#endif
#ifndef MOVING_RAYS
#define MOVING_RAYS 2
#endif
#ifndef MOVING_PRIOR
#define MOVING_PRIOR 4.0
#endif
static const float kMovingLeast = MOVING_LEAST;  // cm
static const float kMovingFiner = MOVING_FINER;  // halvings of a cell where the ray was shorter than it
static const float kMovingWider = 2;             // doublings to the wide one
static const float kMovingPrior = MOVING_PRIOR;  // samples: what the wide one's light counts for in a new cell
static const uint kMovingRays = MOVING_RAYS;     // rays of each kind a cell takes a frame
static const uint kMovingMost = 65536;           // cells lit a frame; of more a part, each in its turn
static const float kMovingSamples = 32;          // the mean's
static const uint kMovingKeep = 8;               // frames of the cache's clock

// The side a cell is seen from (14 bits a coordinate, octahedral), whether it is a strand's (HitLift),
uint MovingSide(float3 n, bool strand) {
  const uint u = BounceOct(n);
  return ((u & 0xFFFFu) >> 2) | ((u >> 18) << 14) | (strand ? 1u << 28 : 0u);
}
float3 MovingSideOf(uint v, out bool strand) {
  strand = (v >> 28 & 1u) != 0;
  return BounceUnoct((v & 0x3FFFu) << 2 | (v >> 14 & 0x3FFFu) << 18);
}

// Where a ray met something that moves, in that thing's space, in its units.
struct MovingPlace {
  float3 at, n, tangent, bitangent;
  float level;  // its cell's: the size's log2
  float wide;   // and the wide one's
  uint of;      // whose
};

template <typename Query>
MovingPlace MovingPlaceOf(inout Query query, float3 normal, float distance) {
  MovingPlace p;
  const float t = query.CommittedRayT();
  // (The ray's direction in the thing's space is as many of its units long as a cm has.)
  const float3 way = query.CommittedObjectRayDirection();
  const float units = length(way), full = ceil(log2(max(distance * (1.0 / 32), kMovingLeast) * units));
  p.at = query.CommittedObjectRayOrigin() + way * t;
  const float3x4 m = query.CommittedObjectToWorld3x4();
  p.n = normalize(mul(normal, (float3x3)m));
  Basis(p.n, p.tangent, p.bitangent);
  // At a collar, rays only 1-2 cm long shared an 8 cm cell with the shadow under the chin. Let
  // the shortest rays reach 2 cm cells on people. Keep the distance limit, props and wide cells.
  const bool person = (query.CommittedInstanceContributionToHitGroupIndex() & 1u) != 0;
  const float close = person ? ceil(log2(max(distance * (1.0 / 32), kMovingLeast * 0.25) * units)) : full;
  p.level = clamp(floor(log2(max(t, 1e-3) * units)), close - kMovingFiner, full);
  p.wide = full + kMovingWider;
  p.of = query.CommittedInstanceID() + query.CommittedGeometryIndex();
  if (!person) {  // a prop's
    const int3 metre = int3(floor((float3(m[0].w, m[1].w, m[2].w) - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz) * 0.01));
    p.of ^= Hash(asuint(metre.x) ^ Hash(asuint(metre.y) ^ Hash(asuint(metre.z))));
  }
  return p;
}

// The key of the cell of that place and level, and its bucket.
uint MovingKey(MovingPlace p, float level, float2 jitter, out uint bucket) {
  const float3 a = abs(p.n);
  const int3 cell = int3(floor(p.at / exp2(level) + p.tangent * (jitter.x - 0.5) + p.bitangent * (jitter.y - 0.5)));
  // The octant and which axis is its longest.
  const uint side = (p.n.x < 0 ? 1u : 0u) | (p.n.y < 0 ? 2u : 0u) | (p.n.z < 0 ? 4u : 0u) |
                    (a.x >= a.y && a.x >= a.z ? 0u : a.y >= a.z ? 8u : 16u);
  const uint light = responsive & 0xFF00FF00u;  // the counts of the shots and of the lights' changes
  const uint h = Hash(asuint(cell.x) ^ Hash(asuint(cell.y) ^ Hash(asuint(cell.z) ^
                                                                Hash(p.of ^ Hash(light ^ (uint(level + 64) | side << 16))))));
  bucket = h % (kMovingSlots / kMovingWays);
  return Hash(h ^ 0x9E3779B9u) | 1u;
}

#if MOVING_UPDATE || PROBE_EYE
// The light where a ray from a cell meets something that moves: what the cells there have by now. It asks for none, so
// where no ray of the picture went there may be none. The cell of that ray's length, else a larger one, the wide one
// last. `free`: the share of it that is not the day's.
template <typename Query>
bool MovingKept(inout Query query, float3 normal, float distance, inout uint state, out float3 light,
                out float free) {
  light = 0;
  free = 0;
  if ((query.CommittedInstanceID() & kAlphaNoRecord) != 0) return false;
  const MovingPlace place = MovingPlaceOf(query, normal, distance);
  const float2 jitter = float2(Random(state), Random(state));
  const uint clock = BounceClock();
  [loop] for (float level = place.level; level <= place.wide; ++level) {
    uint bucket, slot = ~0u;
    const uint key = MovingKey(place, level, jitter, bucket), first = bucket * kMovingWays;
    const uint4 a = State.Load4(kMovingKeysAt + first * 4), b = State.Load4(kMovingKeysAt + first * 4 + 16);
    [unroll] for (uint i = 0; i < 4; ++i) {
      if (a[i] == key) slot = first + i;
      if (b[i] == key) slot = first + 4 + i;
    }
    if (slot == ~0u || ((clock - (State.Load(kMovingAskedAt + slot * 4) >> 16)) & 0xFFFFu) > kMovingKeep) continue;
    const float4 kept = BounceUnpack(State.Load2(kMovingSnapshotAt + slot * 8), free);
    if (!(kept.w > 0)) continue;
    light = kept.rgb;
    return true;
  }
  return false;
}
#else
// The slot of the cell `key` in `bucket`, claimed for it where it has none, its light 0 then; ~0 where all are in use.
uint MovingSlot(uint bucket, uint key) {
  const uint first = bucket * kMovingWays;
  const uint4 a = State.Load4(kMovingKeysAt + first * 4), b = State.Load4(kMovingKeysAt + first * 4 + 16);
  [unroll] for (uint i = 0; i < 4; ++i) {
    if (a[i] == key) return first + i;
    if (b[i] == key) return first + 4 + i;
  }
  [loop] for (uint j = 0; j < kMovingWays; ++j) {
    const uint slot = first + j;
    uint held;
    State.InterlockedCompareExchange(kMovingKeysAt + slot * 4, 0, key, held);
    if (held == 0 || held == key) return slot;
  }
  return ~0u;
}

// The light at a ray's hit on something that moves (`hit` translated world, `normal` HitNormal's; `strand`: on a strand,
// HitLift's): true with it in `light` and its day's share in g_day, else the hit pays for itself. Either way the cell is
// asked for, and lit after this frame's pixels.
template <typename Query>
bool MovingLight(inout Query query, float3 hit, float3 normal, bool strand, float distance, inout uint state,
                 out float3 light) {
  light = 0;
  if ((bounce_flags & (kBounceOn | kMovingOff)) != kBounceOn) return false;
  if ((query.CommittedInstanceID() & kAlphaNoRecord) != 0) return false;  // (nothing to know it by)
  const MovingPlace place = MovingPlaceOf(query, normal, distance);
  const float2 jitter = float2(Random(state), Random(state));
  const uint clock = BounceClock();
  bool found = false;
  const uint4 point_hit = uint4(asuint(hit), MovingSide(normal, strand));
  uint offer = ~0u, wide = ~0u;
  // Its own cell, then the wide one: for its light where the first has none, and to have some when a new one needs it.
  [loop] for (uint i = 0; i < 2; ++i) {
    uint bucket;
    const uint key = MovingKey(place, i == 0 ? place.level : place.wide, jitter, bucket), slot = MovingSlot(bucket, key);
    if (slot == ~0u) continue;
    const uint asked_at = kMovingAskedAt + slot * 4, lot = clock << 16 | PointRank(point_hit, Hash(BounceFrame())) >> 16;
    uint was = State.Load(asked_at);
    bool wins = false;  // the highest lot of the frame so far
    // On clock wrap only one ray may replace the previous timestamp.
    if (was >> 16 != clock && lot < was) {
      const uint old = was;
      State.InterlockedCompareExchange(asked_at, old, lot, was);
      wins = was == old;
    }
    if (!wins && lot > was) {
      State.InterlockedMax(asked_at, lot, was);
      wins = lot > was;
    }
    const bool lists = wins && was >> 16 != clock;  // the frame's first
    if (lists) {
      uint n;
      State.InterlockedAdd(kMovingCountAt, 1u, n);
      if (n < kMovingSlots) State.Store(kMovingListAt + n * 4, slot);
    }
    if (lists) State.Store4(kMovingPointsAt + slot * 16, point_hit);
    if (i == 1) wide = slot;
    if (wins || lot == was) {
      if (i == 0) offer = slot;
      else OfferPoint(kBounceSlots + slot, point_hit, ~0u);
    }
    const uint2 kept = State.Load2(kMovingLightAt + slot * 8);
    if (!found) {
      float free;
      const float4 v = BounceUnpack(kept, free);
      if (v.w > 0) {
        found = true;
        light = v.rgb;
        g_day = 1 - free;
      }
    }
    // Keep wide cells warm on a stable subset of hits, and always ask on a miss.
    if (found && (lot & 15u) != 0) break;
  }
  if (offer != ~0u) OfferPoint(kBounceSlots + offer, point_hit, wide);
  return found;
}
#endif
