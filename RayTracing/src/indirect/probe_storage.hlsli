// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

// We tell the day's light from the rest (lamps, fires, what glows), for the day's alone is shown as strong as the eye
// has adjusted to it. Each light we
// keep, a probe's texel's and a cache cell's, comes with the share of it that did not begin as the sun's or the sky's:
// by the log of the one part against the other, so that the lesser one is right within 5% (255 steps) however little of
// the whole it is. 0 none of it, the last step all.
static const float kFreeFrom = -16, kFreeStops = 26;
uint FreeCode(float share, float steps) {
  if (!(share > 0)) return 0;
  const float x = (log2(share / max(1 - share, 1e-9)) - kFreeFrom) / kFreeStops;
  return uint(clamp(round(x * steps), 1.0, steps));
}
float FreeShare(uint code, uint steps) {
  if (code == 0 || code == steps) return code == 0 ? 0 : 1;
  const float x = exp2(float(code) * (kFreeStops / float(steps)) + kFreeFrom);
  return x / (1 + x);
}
// The day's share of the light that the last lookup gave: the cascades' or a cell's.
static float g_day = 0;
void DayOfLight(float3 light, float free) {
  const float whole = Luminance(light);
  g_day = whole > 0 ? 1 - saturate(free / whole) : 0;
}
// And of a surface's: what it gives back in all, and of the day.
float DayOf(float3 all, float3 day) {
  const float whole = Luminance(all);
  return whole > 0 ? saturate(Luminance(day) / whole) : 0;
}
// A turned ray's record, eight halves: the day's light, the rest of it, its signed distance. None but the distance is ever
// under 0. So the sign of the rest's blue says whether a cut changed the lamps where the ray ended.
struct RayFound {
  float3 day, rest;
  bool cut;
  float distance;
};
uint4 RayRecord(RayFound r) {
  const float most = 60000;
  const uint3 day = f32tof16(clamp(r.day, 0, most)), rest = f32tof16(clamp(r.rest, 0, most));
  return uint4(day.r | day.g << 16, day.b | rest.r << 16, rest.g | rest.b << 16 | (r.cut ? 0x80000000u : 0u),
               f32tof16(clamp(r.distance, -most, most)));
}
RayFound RayOf(uint4 v) {
  RayFound r;
  r.day = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  r.rest = float3(f16tof32(v.y >> 16), f16tof32(v.z), f16tof32((v.z >> 16) & 0x7FFFu));
  r.cut = (v.z >> 31) != 0;
  r.distance = f16tof32(v.w);
  return r;
}
// Each irradiance texel's hysteresis from its own updates (probe_flags kAdaptive; docs/recon.md, "The probes'
// memory"). A texel keeps w, how far the mean of its last updates (kWindow: about 33 of them; kToldWindow, about 10, while
// it is told that the light changes) is from the texel as it stands, u, the mean of their squares about that (over about
// 100, kSpreadMemory), both as shares of the texel's light, and n, the updates its own mean is made of: one count for the
// day's light, one for the rest, which a cut's other lamps begin again alone (kSeenShotShift). An update of more rays
// than kUpdateRays (RecordUpdateAsked) counts as that many more in all of it.
//   The share the texel keeps is 1 - 2 t^2 / u within [hysteresis, kMaxHysteresis], t = kNoiseTarget: slower where
//   rare bright rays scatter the updates (a room's few rays to its windows), the running mean's n / (n + 1) at most.
//   Early updates count kLearnBy / (n + kLearnBy) for the extra bounce each brings. A young mean that has
//   already had extra rays goes to the running mean sooner (probes.hlsl, ShareOfNext).
//   The light has changed once w is beyond kChangeSure times its own noise and kChangeLeast: the texel goes to what
//   the window saw, and its mean starts again from there as from kAgainUpdates updates. Light that is gone asks for more
//   (where few rays bring it, a while without any is no news).
// The spread is taken about the window's mean and not about the texel (as until 2026-12-24, with a second, quick mean):
// there a change counted as noise, light that went was never told from it, and a place lit through a wall not there yet
// kept that light one to two minutes. And w and u follow the texel as that moves: w left as it was, the first updates of a
// new light in a place that had been dark, hundreds of times the texel then, multiplied it once more when it had long come
// up to them: twenty times too bright a few seconds after a load, and minutes until that was gone.
// Kept after every probe's irradiance map in the same buffer (kTexelMoments, kTexelMeanBytes a texel; probes.hlsl,
// TexelMean): the texel's two parts at full precision (a half float cannot take the small steps a slow average makes:
// they rounded away and a texel stalled short of a change), w and u as halves, and the two means' counts; the half map is written from it for the pixels to read.
static const float kNoiseTarget = 0.008, kMaxHysteresis = 0.999, kSpreadFloor = 0.0025;
static const float kWindow = 0.97, kToldWindow = 0.9, kChangeSure = 5, kChangeLeast = 0.1, kAgainUpdates = 16;
static const float kSpreadMemory = 0.99, kSpreadFrom = 8;  // (after its first updates, far off the light as they are)
static const float kLearnBy = 3, kLearnUpdates = kLearnBy / 0.03 - kLearnBy, kMostUpdates = 4000;
static const float kDistanceCap = 4;        // spacings: farther is all the same to a probe's 8 neighbours' points
static const float kMinFrontFace = 0.2;     // spacings: a probe nearer a surface than this moves off it
static const float kMaxOffset = 0.45;       // spacings: a probe's furthest move from its cell
static const uint kRelocateUpdates = 8;     // a probe moves during its first updates in its cell, then stays put
static const float kMaxIrradiance = 60000;  // nits: the maps' half floats end at 65,504 (an infinity would stay)

struct ProbeState {
  float3 offset;  // world, cm: its move off its cell's point (relocation)
  uint flags;     // kActive, kLit
  int3 cell;      // the cell it holds (a slot is reused as the lattice scrolls)
  uint updates;
};

ProbeState LoadState(uint p) {
  const uint4 a = State.Load4(p * kStateBytes), b = State.Load4(p * kStateBytes + 16);
  ProbeState s;
  s.offset = asfloat(a.xyz);
  s.flags = a.w;
  s.cell = int3(b.xyz);
  s.updates = b.w;
  return s;
}

void StoreState(uint p, ProbeState s) {
  State.Store4(p * kStateBytes, uint4(asuint(s.offset), s.flags));
  State.Store4(p * kStateBytes + 16, uint4(uint3(s.cell), s.updates));
}

// A probe index within a cascade: its storage slot, and the cell that slot holds while the lattice starts at `origin`.
int3 SlotOf(uint i) { return int3(i % kDims.x, (i / kDims.x) % kDims.y, i / (kDims.x * kDims.y)); }
int3 Wrap(int3 v) { return ((v % kDims) + kDims) % kDims; }
int3 CellOf(Cascade c, int3 slot) { return c.origin + Wrap(slot - c.origin); }
uint IndexOfCell(Cascade c, int3 cell) {
  const int3 slot = Wrap(cell);
  return c.first_probe + uint(slot.x + kDims.x * (slot.y + kDims.y * slot.z));
}

#include "lighting/octahedron.hlsli"

// A texel's light, and how much of it is not the day's (nits).
float4 TexelLight(uint2 v) {
  const float3 light = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  return float4(light, Luminance(light) * FreeShare(v.y >> 24, 255));
}
uint2 TexelPack(float4 light) {
  const float whole = Luminance(light.rgb);
  return uint2(f32tof16(light.r) | (f32tof16(light.g) << 16),
               f32tof16(light.b) | FreeCode(whole > 0 ? light.w / whole : 0, 255) << 24);
}
float4 IrradianceTexel(uint p, uint2 t) {
  return TexelLight(Irradiance.Load2(p * kIrradianceBytes + (t.y * kIrradianceSide + t.x) * 8));
}

float2 DistanceTexel(uint p, uint2 t) {
  const uint v = Distance.Load(p * kDistanceBytes + (t.y * kDistanceSide + t.x) * 4);
  return float2(f16tof32(v), f16tof32(v >> 16));
}

#include "lighting/light_shape.hlsli"
uint4 ShapeHalves(float4 a, float4 b) { return f32tof16(min(a, kMaxIrradiance)) | f32tof16(min(b, kMaxIrradiance)) << 16; }
void StoreShape(uint p, LightShape l) {
  const uint at = kLightShapes + p * kShapeBytes;
  Irradiance.Store4(at, ShapeHalves(l.mean, l.x));
  Irradiance.Store4(at + 16, ShapeHalves(l.y, l.z));
  const uint4 second = f32tof16(l.second);
  Irradiance.Store2(at + 32, second.xz | second.yw << 16);
}
LightShape LoadShape(uint p) {
  const uint at = kLightShapes + p * kShapeBytes;
  const uint4 a = Irradiance.Load4(at), b = Irradiance.Load4(at + 16);
  const uint2 c = Irradiance.Load2(at + 32);
  LightShape l;
  l.mean = f16tof32(a);
  l.x = f16tof32(a >> 16);
  l.y = f16tof32(b);
  l.z = f16tof32(b >> 16);
  l.second = f16tof32(uint4(c.x, c.x >> 16, c.y, c.y >> 16));
  return l;
}

// Bilinear lookups in a probe's bordered maps (the border keeps the four texels inside the map).
// Wide loads read both horizontal neighbours in one Load4 / Load2 per row (exact same result, half the loads).
float4 SampleIrradiance(uint p, float3 d) {
  const float2 x = (OctFromDirection(d) * 0.5 + 0.5) * kIrradianceInside + 0.5;  // texel centres at .5; border at 0
  const uint2 a = uint2(clamp(floor(x), 0, kIrradianceSide - 2));
  const float2 f = saturate(x - a);
  const uint row0 = p * kIrradianceBytes + (a.y * kIrradianceSide + a.x) * 8;
  const uint4 r0 = Irradiance.Load4(row0), r1 = Irradiance.Load4(row0 + kIrradianceSide * 8);
  return lerp(lerp(TexelLight(r0.xy), TexelLight(r0.zw), f.x), lerp(TexelLight(r1.xy), TexelLight(r1.zw), f.x), f.y);
}

float2 SampleDistance(uint p, float3 d) {
  const float2 x = (OctFromDirection(d) * 0.5 + 0.5) * kDistanceInside + 0.5;
  const uint2 a = uint2(clamp(floor(x), 0, kDistanceSide - 2));
  const float2 f = saturate(x - a);
  const uint row0 = p * kDistanceBytes + (a.y * kDistanceSide + a.x) * 4;
  const uint2 r0 = Distance.Load2(row0), r1 = Distance.Load2(row0 + kDistanceSide * 4);
  const float2 c00 = float2(f16tof32(r0.x), f16tof32(r0.x >> 16));
  const float2 c10 = float2(f16tof32(r0.y), f16tof32(r0.y >> 16));
  const float2 c01 = float2(f16tof32(r1.x), f16tof32(r1.x >> 16));
  const float2 c11 = float2(f16tof32(r1.y), f16tof32(r1.y >> 16));
  return lerp(lerp(c00, c10, f.x), lerp(c01, c11, f.x), f.y);
}
