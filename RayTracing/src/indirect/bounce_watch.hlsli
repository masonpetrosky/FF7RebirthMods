// How much of a cell's light one frame's rays give it (bounce_cache.hlsli; BounceUpdate, probes.hlsl), so that it stands
// still while nothing changes and follows what does. SPDX-License-Identifier: MIT
//
// A cell has one ray a frame, and in a room by day one ray in some hundreds finds the sun on the floor, a thousand times
// as bright as the rest. A mean of 32 frames was dark, jumped to ten times its light at such a ray and faded again, and
// all the pixels round it with it: patches on a hall's ceiling that came and went (docs/recon.md, "Light that came and
// went"). So a cell's light is the mean of up to kBounceMaxSamples of its samples. How many it takes goes by how far they
// lie apart: the cell under a lamp, whose samples are alike, stays quick.
//   The light may change all the same, and then fewer are enough again:
//   - it is told: the sun or the scene changes, or a lamp whose light reaches the cell tells of it (lamp_marks.h). Not by
//     the cells its rays meet: each told the next until a whole hall was told all the time, by cells not in use that had
//     kept what they were told last (Cosmo Canyon's inn, 2026-12-29);
//   - it finds so by itself. Each sample x has a place against the cell's light L, x / (x + L), from 0 to 1, so that no
//     bright ray counts for more than another. The mean place of the last 33 or so leaves that of the last 500. It can
//     be chance (in one cell in 200 at a time), so this shortens its memory to 128 and no more; if the light does
//     change, it is found again.
//   A cell that no ray asks for is not updated. After a while it begins with the short memory when one does again.
// Included by the cache's passes, after bounce_cache.hlsli.

static const float kWatchLately = 1.0 / 33, kWatchUsual = 1.0 / 512;
static const float kWatchNoise = 0.01;  // what a cell's light may err by, by its own samples' spread, before it takes more
static const float kWatchSure = 4;      // times the noise of the last ones' mean place, and a ray or two, are no change
static const uint kWatchLearnt = 64;    // samples before it judges
static const uint kWatchTold = 40;      // frames
static const uint kWatchKnown = 32, kWatchGuessed = 128;  // the samples it keeps to where it is told, and where it finds
// A cell so long not asked for was not updated all the while a lamp told of a change (Settings::tell_updates, lamps.hpp).
static const uint kWatchAsleep = 192;

struct BounceWatch {
  float usual, lately;  // the mean place of its samples, the long mean and the short
  float scatter;        // the mean square of their distance from the usual
  float spread;         // of their light's from the cell's, as a share of that
  uint n;               // the samples its light is made of
  uint told;            // frames left
  bool found;           // now
};

BounceWatch BounceWatchOf(uint3 v) {
  BounceWatch w;
  w.usual = float(v.x & 0xFFFFu) / 65535;
  w.lately = float(v.x >> 16) / 65535;
  w.scatter = float(v.y & 0xFFFFu) / (4 * 65535.0);
  w.spread = f16tof32(v.y >> 16);
  w.n = v.z & 0xFFFFu;
  w.told = (v.z >> 16) & 255u;
  w.found = false;
  return w;
}

// As if it had just been told that its light changes.
void BounceTell(uint slot) {
  const uint at = kBounceWatchAt + slot * 12 + 8;
  State.Store(at, (State.Load(at) & 0xFFFFu) | (kWatchTold << 16));
}

// `u`, 0 to 1: a long mean's steps are less than the codes', and rounded all one way they would not count.
uint3 BounceWatchCode(BounceWatch w, float u) {
  const uint usual = min(uint(saturate(w.usual) * 65535 + u), 65535u);
  const uint lately = min(uint(saturate(w.lately) * 65535 + u), 65535u);
  const uint scatter = min(uint(saturate(4 * w.scatter) * 65535 + u), 65535u);
  return uint3(usual | (lately << 16), scatter | (HalfOf(min(w.spread, 6e4), u) << 16),
               w.n | (w.told << 16));
}

// The share of the cell's light, `before` till now, that this frame's `sample` gets, the mean of `rays` rays. `told`:
// that what lights the cell changes.
float BounceShare(inout BounceWatch w, float before, float sample, uint rays, bool told) {
  const uint had = w.n;
  w.told = told ? kWatchTold : max(w.told, 1u) - 1;
  w.n = min(had + rays, uint(kBounceMaxSamples));
  if (had == 0) {
    w.usual = w.lately = 0.5;
    w.scatter = 0;
    w.spread = 1;
    return 1;
  }
  const float place = (sample + 1e-3) / (sample + before + 2e-3), off = (sample - before) / max(before, 1e-3);
  const float young = float(rays) / w.n, late = kWatchLately * rays, slow = max(kWatchUsual * rays, young);
  w.lately = lerp(w.lately, place, max(late, young));
  w.usual = lerp(w.usual, place, slow);
  w.scatter = lerp(w.scatter, (place - w.usual) * (place - w.usual), slow);
  w.spread = min(lerp(w.spread, off * off, slow), 6e4);
  if (had >= kWatchLearnt && abs(w.lately - w.usual) > kWatchSure * sqrt(w.scatter * (late * 0.5)) + 1.5 * late) {
    w.found = true;
    w.usual = w.lately;
    w.n = min(w.n, kWatchGuessed);
  }
  if (w.told != 0 || (bounce_flags & kBounceShortMean) != 0) w.n = min(w.n, kWatchKnown);
  const float mean = float(rays) / w.n, alike = rays * (2 * kWatchNoise * kWatchNoise) / max(w.spread, 1e-6);
  return max(mean, min(alike, rays * (1.0 / kWatchKnown)));
}
