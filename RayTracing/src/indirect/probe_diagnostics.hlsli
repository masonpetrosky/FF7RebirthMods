// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

// A wave's count of its lanes where `yes`, into a field of the block; its most of `value` (a float's bits order as
// a uint's where it is 0 or more); its sum of `value` in half nits, each lane's at most 4096 nits (a frame's counted
// pixels, 518k at 4K DLAA, stay under the field's 2^32).
void HealthCount(uint field, bool yes) {
  const uint n = WaveActiveCountBits(yes);
  if (WaveIsFirstLane() && n != 0) State.InterlockedAdd(kHealthAt + field * 4, n);
}
void HealthMost(uint field, float value) {
  const float most = WaveActiveMax(isfinite(value) ? max(value, 0.0) : 0.0);
  uint was;
  if (WaveIsFirstLane() && most > 0) State.InterlockedMax(kHealthAt + field * 4, asuint(most), was);
}
void HealthSum(uint field, float value) {
  const uint sum = WaveActiveSum(uint(clamp(isfinite(value) ? value : 4096.0, 0.0, 4096.0) * 2.0));
  if (WaveIsFirstLane() && sum != 0) State.InterlockedAdd(kHealthAt + field * 4, sum);
}
static const float kCharReach = 100.0;     // cm: past it the characters' rays take the probes' light (far_light.hlsli)
static const float kMovingReach = 800.0;   // cm to check for moving walls missing from the static probes
// The share of the probes' light at the second moving thing in a row on a ray's way, where no cell has the light there
// (moving_cells.hlsli: in a cut's first frame, and for glossy rays). It stands among others, inside a set as a rule, and
// the probes see none of them: what a bounce more would find, near enough.
//   Where the camera is inside something closed that moves, it is as much less as the day in there is less than outside.
static const float kHemmedIn = 0.4;
float HemmedIn() { return kHemmedIn * EyeEnclosed(); }
static const uint kActive = 1, kLit = 2;    // a probe's flags: not in geometry; blended since it took its cell
// Lamps build 4: set by Trace when this update's rays meet the reach of a lamp the kept list marks (its coming, going
// or a change of its colour is recent); Blend then takes the update as a change of light (the base hysteresis), and
// the state it writes comes back without it.
static const uint kLampMarked = 4;
// ... set by Blend after an update that was told of a change: by that, or by `responsive`.
static const uint kTold = 8;
// ... in bits 4-7 the count of the shots (`responsive`'s fourth byte) at the probe's last update. The game's cutscenes
// light every shot by lamps of its own: where a cut brought or took one, the lamps' light that the probe has is the last
// shot's, and its texels start that mean again: anew where at least kOtherLamps of the rays they weigh met such a place,
// from kAfreshUpdates updates where fewer did. The day's light is a mean of its own, and stays: begun again with the
// rest, from 64 rays of which a few find a window, it lit Cloud and the doors by the luck of those for a second.
static const uint kSeenShotShift = 4, kSeenShots = 15;
static const float kOtherLamps = 0.125;
bool SeenShot(uint flags) { return (((responsive >> kShotShift) ^ (flags >> kSeenShotShift)) & kSeenShots) == 0; }
// A cut's first frame (probes::RecordUpdateAtOnce) is for a part of the probes, where the cut's lamps give or gave their
// light, and for those new to their cells. OnlyPart: whether this pass is; InPart: whether a cell is in it.
bool OnlyPart(Cascade c) { return (c.part_last >> 24) != 0; }
bool InPart(Cascade c, int3 cell) {
  const int3 at = cell - c.origin;
  const uint3 bytes = uint3(0, 8, 16);
  return all(at >= int3((c.part_first >> bytes) & 255u)) && all(at <= int3((c.part_last >> bytes) & 255u));
}
// ... and in its flags' second byte the count of the lights' changes the probe has taken in (`responsive`'s second
// byte: another lighting mode, probes.cpp): behind it, its texels start their means again from kAfreshUpdates updates.
static const uint kLightShift = 8;
static const float kAfreshUpdates = 4;
