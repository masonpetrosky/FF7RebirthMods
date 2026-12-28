// What the probes, reflections, water, and PathIndirect shaders share (src/probes.hlsl, src/path_indirect.hlsl,
// src/reflections.hlsl, src/water_reflect.hlsl): the bindings of the probes' root signature (src/probes.cpp),
// their constants, a probe's state and maps, and the cascades' irradiance at a point.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PROBES_COMMON_HLSLI
#define FF7RT_PROBES_COMMON_HLSLI

#include "probes_shared.h"
#include "view_layout.h"
#include "sky_level.hlsli"

Texture2D<float> Depth : register(t0);       // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);   // world normal * 0.5 + 0.5 (hair: surface_rays.hlsli)
Texture2D<float4> GBufferB : register(t2);   // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);    // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
ByteAddressBuffer AlbedoRecords : register(t7);  // albedo.hlsli
ByteAddressBuffer AlbedoTiles : register(t8);
ByteAddressBuffer SectionAlbedo : register(t9);
ByteAddressBuffer Soup : register(t10);      // gi_light.hlsli
ByteAddressBuffer SkyLevelIn : register(t11);  // Level's: float3 the sky's colour (nits)
ByteAddressBuffer LampsIn : register(t12);     // lamps.hlsli's: the game's lamps, lamp_count of them
// The passes of the characters' diffuse light take what lies past their rays' reach by its shape (far_light.hlsli).
#define FAR_LIGHT (PATH_INDIRECT_CHAR || GATHER_CACHED)
#if BOUNCE_EMISSIVE
Texture2D<float2> Velocity : register(t13);
#elif FAR_LIGHT
Texture2D<float4> GBufferD : register(t13);  // hair: which way is out of the head (without it, G-buffer A)
#endif
#if ACCUMULATE || PROBE_PIXEL || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR
RWByteAddressBuffer Out : register(u1);      // float4 a pixel of the view rect, out_pitch pixels a row (or reflections buffer)
#endif
#if !ACCUMULATE && (PROBE_SAMPLE || PROBE_PIXEL || PROBE_PIXEL_EXTRA || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR || PATH_GLOW || BOUNCE_EMISSIVE)
RWTexture2D<float4> EnvironmentIrradianceB : register(u0);
#endif
RWByteAddressBuffer Rays : register(u4);        // the updated probes' rays: float4 (radiance, signed distance)
RWByteAddressBuffer Irradiance : register(u5);  // a probe's 8 x 8 texels, half4 each
RWByteAddressBuffer Distance : register(u6);    // a probe's 16 x 16 texels, half2 each (in spacings)
RWByteAddressBuffer State : register(u7);       // a probe's ProbeState, 32 bytes
RWByteAddressBuffer Fit : register(u8);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
RWByteAddressBuffer WorkBuf : register(u9);  // shared work buffer (probes/PathIndirect: pixel_lists.hlsli; reflections: history, lists)

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/gi.cpp, LightInputs
#include "light_constants.hlsli"
};

// A cascade and ProbeConstants (shared layout in probes_shared.h).
struct Cascade {
  FF7RT_CASCADE_FIELDS
};
cbuffer ProbeConstants : register(b2) {
  FF7RT_PROBE_CONSTANTS_FIELDS(Cascade)
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#define FF7RT_PIXEL_MARKS Fit
#include "surface_rays.hlsli"
// A test's picture of our light by where it began (the toggle `day`, 2 and 3): 0 all, 1 the day's alone, 2 all but the
// day's.
uint DayPart() { return (probe_flags >> kDayPartShift) & 3u; }
// The player's own lift of the bounced light where it is shown (1: as traced).
float BouncedLevel() { return float(probe_flags >> kBouncedLevelShift) / kBouncedLevelSteps; }
// How much of the sun and the sky a secondary hit gets in this view (gi.hlsl, Level): all of it, place by place
// (bake_light.hlsli). Without a grid of the bake it is as much as the view's own light allows.
float2 BounceGains() {
  const float3 view = asfloat(SkyLevelIn.Load3(20));
  return view.x > 0 ? view.yz : 1;
}
float3 BounceSky() { return asfloat(SkyLevelIn.Load3(0)) * BounceGains().y; }
float3 BounceSun() { return sun_color * BounceGains().x; }

static const uint kStatic = 0x02;           // InstanceMask bit of the environment alone (draws.hpp)
static const uint kDynamic = 0x04;          // InstanceMask bit of the characters and props alone (draws.hpp)
static const uint kBodies = 0x08;           // and of what casts of the people and creatures (draws.hpp)
// What stands between a surface a ray met and one of the game's broad fill lights (lamps::Lamp::extra 1), of what
// `mask` holds. They shine on their cast from beyond the set's walls, and the game shadows them by nothing. They light
// what a ray meets as they light the picture (direct_light.hlsl, kFlagFills): people alone shade them. Behind the
// walls they were lost to the bounce, and as the strongest lamps by far they took nearly every pick of a flying cabin's
// hits (LampsOverPiStochastic): no light most times, and all of it at once at the others.
uint FillMask(uint mask) { return (mask & kDynamic) != 0 ? kBodies : 0u; }

#include "bake_light.hlsli"
#include "room_cells.hlsli"
// What the artists dim for a shot on their cast and its set, the sun and the ambient light, they dim on the surfaces
// marked for it (game_surface.hlsli). Whether a thing that a ray met is marked is the picture's to tell: at the point
// itself where the view shows it. A hidden character or prop goes by the pixel the ray began at, if that is a
// character's (most such rays meet its own body), else as one of the cast: g_pixel_marks.
static uint g_pixel_marks = kSunDimmed | kAmbientDimmed;
void NoteMarks(float material, bool on_character) {
  g_pixel_marks = kSunDimmed | kAmbientDimmed;
  if (on_character) g_pixel_marks &= MaterialByte(material);
}
// Whether what a ray met at `hit` (translated world) has the mark `mark`; `hidden`: where the view does not show it.
bool MarkedAt(float3 hit, uint mark, bool hidden) {
#if !NO_SCENE_PIXELS  // (the water's pass has its own textures in their place)
  const float4 clip = hit.x * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP] +
                      hit.y * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1] +
                      hit.z * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2] +
                      ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 3];
  const float2 at = clip.xy / max(clip.w, 1e-3) * float2(0.5, -0.5) + 0.5;
  if (clip.w > 0 && all(at >= 0) && all(at < 1)) {
    const int3 pixel =
        int3(ViewRows[FF7RT_ROW_RECT_MIN].xy + floor(at * ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy), 0);
    // (What is seen there is as far as the point, within half a percent.)
    if (abs(Depth.Load(pixel) * clip.w - clip.z) < 0.005 * clip.z)
      return (MaterialByte(GBufferB.Load(pixel).a) & mark) != 0;
  }
#endif
  return hidden;
}
// How much of the sun there is on a character or a prop that a ray met at `hit`. For a shot the artists take part of it
// off their cast, or all, and light it by lamps in its place (sun_scale.hlsli; `taken` the share). Lit by both at our
// hits, a shirt threw back light that nobody saw on it.
float SunOnMoving(float3 hit) {
  const float taken = asfloat(SkyLevelIn.Load(kSunTakenAt));
  if (taken == 0) return 1;
  return MarkedAt(hit, kSunDimmed, (g_pixel_marks & kSunDimmed) != 0) ? 1 - taken : 1;
}
// And what they leave of their own ambient light there, which lies under ours in some rooms (fill_light.hlsli). `moving`: on
// a character or a prop. (Scenery out of sight counts as unmarked.)
float AmbientLeftAt(float3 hit, bool moving) {
  const float left = asfloat(SkyLevelIn.Load(kFillDimAt));
  if (left == 1) return 1;
  return MarkedAt(hit, kAmbientDimmed, moving && (g_pixel_marks & kAmbientDimmed) != 0) ? left : 1;
}
// The sun on a surface facing `normal` at a place (E / pi, nits), if a ray from there finds it: 0 where none is worth
// tracing.
float3 SunToward(DayAt place, float3 normal) {
  const float facing = dot(normal, to_sun);
  return facing > 0 ? BounceSun() * (SunWithin(place) * facing / kPi) : 0;
}
#include "sun_map.hlsli"
#include "mist.hlsli"
#include "gi_light.hlsli"
#define FF7RT_FILL_MASK(mask) FillMask(mask)
#include "lamps.hlsli"
#include "glow_lights.hlsli"

static const int3 kDims = int3(32, 32, 16);
// Every probe's irradiance map (probes.hpp's kProbes of them), then each probe's texels' moments.
static const uint kTexelMoments = kCascades * uint(kDims.x * kDims.y * kDims.z) * kIrradianceBytes;
// And after those the shape of each probe's light (light_shape.hlsli; Blend writes it).
static const uint kLightShapes = kTexelMoments + kCascades * uint(kDims.x * kDims.y * kDims.z) * kMomentsBytes;
// The bounce cache's health block (128 B after its cells' emissive light: probes.hpp's kBounceBytes, probes::Health):
// a frame's counts of what feeds the environment's light, stamped and cleared by BounceBegin and copied back at the
// next frame's RecordBounceCache, so a run whose environment whitens names the source in the log (2026-12-11: a
// hall run's environment rose 1.17x a frame to the display's peak, its characters as they were; docs/recon.md).
static const uint kHealthAt = kCascades * uint(kDims.x * kDims.y * kDims.z) * kStateBytes + kBounceSlots * 52 + 16;
static const uint kHealthStamp = 0, kHealthCells = 1, kHealthCellsJumped = 2, kHealthCellMost = 3,
                  kHealthDirectMost = 4, kHealthBouncedMost = 5, kHealthUnfinite = 6, kHealthVisited = 7,
                  kHealthInjected = 8, kHealthInjectedCapped = 9, kHealthPixels = 10, kHealthPixelsBright = 11,
                  kHealthMoving = 12,  // the cells of what moves that were lit
                  kHealthPixelMost = 13, kHealthGlowBright = 14, kHealthPixelsOurs = 16, kHealthBakeMost = 17,
                  kHealthGlowMost = 18, kHealthEmissionMost = 19, kHealthPreExposure = 20, kHealthPixelSum = 21,
                  kHealthBakeSum = 22, kHealthGlowSum = 24, kHealthLampsMost = 25, kHealthGlowsMost = 26,
                  kHealthFields = 32;
// After it the probes that Asked lists: how many, a bit for every probe there is, the list.
static const uint kPerCascade = uint(kDims.x * kDims.y * kDims.z);
static const uint kAskedAt = kHealthAt + kHealthFields * 4, kAskedMarksAt = kAskedAt + 16,
                  kAskedListAt = kAskedMarksAt + kCascades * kPerCascade / 8;
// And behind the light on what moves the cells between the probes (room_cells.hlsli).
static const uint kRoomsAt = kAskedListAt + kAskedMost * 4 + kMovingBytes;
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
// The share of the probes' light at the second moving thing in a row on a ray's way. It stands among others, inside a
// set as a rule, and the probes see none of them: what a bounce more would find, near enough.
static const float kHemmedIn = 0.4;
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
// ... in the third how bright the game's bake has the place it stands in (DayBright, 0 to 255). A room or a cave is a
// shell one face thick, and the probes behind it stand in the open: at the shell's corners some of their light came
// through to the points within (a room without a window: 0.5% of the sky). A probe whose place is kMoreBright stops
// brighter than a point's own lights it only where there is no other (kLastResort, a factor of its weight).
static const uint kBrightShift = 16;
static const float kMoreBright = 5;
static const float kLastResort = 1e-12;
uint BrightCode(float bright) { return uint(round(saturate(1 - bright / kDarkest) * 255)); }
bool ProbeOutside(uint flags, float bright) {
  return float((flags >> kBrightShift) & 255u) > (1 - (bright + kMoreBright) / kDarkest) * 255;
}
// How bright a point's own place is, its surface's normal `n` and `v` back along the ray that met it: three quarters of
// a cell out in the air the ray came through (in a corner half a cell along the normal may be behind the other wall).
// In free space half a cell back along the open ray.
float BrightAt(float3 world, float3 n, float3 v, bool free_space) {
  return DayBrightAt(world + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, free_space ? 0.5 * v : 0.75 * normalize(n + v));
}
// A hit's own place gives that too (DayBright of its cell, never above 0); the lookups ask for it themselves otherwise.
static const float kBrightAsk = 1;
// ... and in the fourth the count of the scene's growths (`responsive`'s third byte), for what it knows of the day.
static const uint kGrownShift = 24;
// A texel also keeps how much daylight our scene brings (DayBrings): the mean of its updates, whole for the first ones
// and over the last kDayUpdates later; begun anew when more of the scene has come, or the light is another.
static const float kDayAfresh = 1, kDayUpdates = 100;
// What takes it divides by it (DayHeld, RaiseOf), and one over a rough mean is too much on the whole, by the square of
// that mean's spread: right after a cut a room by day was an eighth too bright for a fifth of a second. So a texel's
// stands as much higher as its rays were few, by this part of that square (its neighbours' take off the rest).
#ifndef FF7RT_DAY_FEW
#define FF7RT_DAY_FEW 0.5
#endif
static const float kDayFew = FF7RT_DAY_FEW;
#ifndef FF7RT_DAY_YOUNG
#define FF7RT_DAY_YOUNG 8.0
#endif
static const float kDayYoung = FF7RT_DAY_YOUNG;  // (probes.hlsl, Rooms)
// We tell the day's light from the rest (lamps, fires, what glows), for the bake bounds the day's alone. Each light we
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
// The daylight that comes to a texel's side (DayBrings) in a byte: from 0.001 nits, steps of 7%; 0 none.
static const float kBringsFrom = -10, kBringsStops = 26;
uint BringsCode(float nits) {
  return nits > 0 ? 1 + uint(round(saturate((log2(nits) - kBringsFrom) / kBringsStops) * 254)) : 0;
}
float BringsNits(uint code) { return code == 0 ? 0 : exp2(float(code - 1) * (kBringsStops / 254) + kBringsFrom); }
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
// A turned ray's record, eight halves: the day's light, the rest of it (its last one's sign: whether a cut changed the
// lamps where it ended), its signed distance and the daylight it met (nits).
struct RayFound {
  float3 day, rest;
  bool cut;
  float distance, met;
};
uint4 RayRecord(RayFound r) {
  const float most = 60000;
  const uint3 day = f32tof16(min(r.day, most)), rest = f32tof16(min(r.rest, most));
  return uint4(day.r | day.g << 16, day.b | rest.r << 16, rest.g | rest.b << 16 | (r.cut ? 0x80000000u : 0u),
               f32tof16(clamp(r.distance, -most, most)) | f32tof16(min(r.met, most)) << 16);
}
RayFound RayOf(uint4 v) {
  RayFound r;
  r.day = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  r.rest = float3(f16tof32(v.y >> 16), f16tof32(v.z), f16tof32((v.z >> 16) & 0x7FFFu));
  r.cut = (v.z >> 31) != 0;
  r.distance = f16tof32(v.w);
  r.met = f16tof32(v.w >> 16);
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
// they rounded away and a texel stalled short of a change), the mean of the daylight our scene brings, w and u as halves,
// and the three means' counts; the half map is written from it for the pixels to read.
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
  float rest;     // the room's light there that is not the day's, as a share of the artists', kMostRest at the most
  float lacks;    // and what it lacks of the least light it should have, 0 to 1 (RoomLacks)
};

// (`updates` shares its word with the two. Past its most it goes on from half of that: an old probe either way, and its
// last bits go on saying whose turn it is of what is asked now and then.)
static const uint kMostRounds = 0xFFFF;
static const float kMostRest = 2.55;

ProbeState LoadState(uint p) {
  const uint4 a = State.Load4(p * kStateBytes), b = State.Load4(p * kStateBytes + 16);
  ProbeState s;
  s.offset = asfloat(a.xyz);
  s.flags = a.w;
  s.cell = int3(b.xyz);
  s.updates = b.w & kMostRounds;
  s.rest = float(b.w >> 16 & 255u) * (kMostRest / 255);
  s.lacks = float(b.w >> 24) * (1.0 / 255);
  return s;
}

void StoreState(uint p, ProbeState s) {
  State.Store4(p * kStateBytes, uint4(asuint(s.offset), s.flags));
  const uint rounds = s.updates > kMostRounds ? s.updates - (kMostRounds + 1) / 2 : s.updates,
             rest = uint(round(saturate(s.rest / kMostRest) * 255)), lacks = uint(round(saturate(s.lacks) * 255));
  State.Store4(p * kStateBytes + 16, uint4(uint3(s.cell), rounds | rest << 16 | lacks << 24));
}

// A probe index within a cascade: its storage slot, and the cell that slot holds while the lattice starts at `origin`.
int3 SlotOf(uint i) { return int3(i % kDims.x, (i / kDims.x) % kDims.y, i / (kDims.x * kDims.y)); }
int3 Wrap(int3 v) { return ((v % kDims) + kDims) % kDims; }
int3 CellOf(Cascade c, int3 slot) { return c.origin + Wrap(slot - c.origin); }
uint IndexOfCell(Cascade c, int3 cell) {
  const int3 slot = Wrap(cell);
  return c.first_probe + uint(slot.x + kDims.x * (slot.y + kDims.y * slot.z));
}

#include "octahedron.hlsli"

// A texel's light, and how much of it is not the day's (nits).
float4 TexelLight(uint2 v) {
  const float3 light = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  return float4(light, Luminance(light) * FreeShare(v.y >> 24, 255));
}
uint2 TexelPack(float4 light, float brings) {
  const float whole = Luminance(light.rgb);
  const uint day = BringsCode(brings) | FreeCode(whole > 0 ? light.w / whole : 0, 255) << 8;
  return uint2(f32tof16(light.r) | (f32tof16(light.g) << 16), f32tof16(light.b) | (day << 16));
}
float4 IrradianceTexel(uint p, uint2 t) {
  return TexelLight(Irradiance.Load2(p * kIrradianceBytes + (t.y * kIrradianceSide + t.x) * 8));
}

float2 DistanceTexel(uint p, uint2 t) {
  const uint v = Distance.Load(p * kDistanceBytes + (t.y * kDistanceSide + t.x) * 4);
  return float2(f16tof32(v), f16tof32(v >> 16));
}

#include "light_shape.hlsli"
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

// The daylight our scene brings to a probe from the side of `d` (its texel nearest to that).
float DayTexel(uint p, float3 d) {
  const float2 x = (OctFromDirection(d) * 0.5 + 0.5) * kIrradianceInside;
  const uint2 t = 1 + uint2(clamp(x, 0.0, kIrradianceInside - 1.0));
  return BringsNits((Irradiance.Load(p * kIrradianceBytes + (t.y * kIrradianceSide + t.x) * 8 + 4) >> 16) & 255u);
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

// How far inside a cascade's reach a world point is, in its cells (ProbesIrradiance): under half a cell, not at all.
float CascadeEdge(Cascade c, float3 world) {
  const float3 offset = world - centre;
  float3 reach = float3(kDims / 2 - 2) - abs(offset) / c.spacing;
  reach.z += offset.z >= 0 ? c.z_shift : -c.z_shift;
  return min(min(reach.x, reach.y), reach.z);
}

// The cells between the probes: a cascade's are a ring (room_cells.hlsli).
float RoomCellCm(uint ring) { return cascades[ring].spacing; }
float RoomReach(uint ring, float3 world) {
  const float edge = CascadeEdge(cascades[ring], world) - 0.5;
  return ring + 1 == kCascades ? (edge >= 0 ? 1 : 0) : saturate(edge * 0.5);
}
uint4 RoomRecord(uint ring, int3 cell) { return State.Load4(kRoomsAt + IndexOfCell(cascades[ring], cell) * kRoomBytes); }

// Whether a probe sees a point `d` spacings off, by its mean distance that way and the mean of the square (Chebyshev's
// bound, cubed; `least` for one it cannot see), and DDGI's crushing of a small weight.
float ProbeSees(float2 moments, float d, float least) {
  if (d <= moments.x) return 1;
  const float variance = abs(moments.x * moments.x - moments.y), past = d - moments.x;
  const float chebyshev = variance / (variance + past * past);
  return max(least, chebyshev * chebyshev * chebyshev);
}
float CrushWeight(float weight) {
  weight = max(1e-6, weight);
  if (weight < 0.2) weight *= weight * weight / (0.2 * 0.2);
  return weight;
}

#include "fill_light.hlsli"

// The probes of cascade `ci` round the world point `world` (its surface's normal `n`, `v` toward the camera or the
// ray's start): their weighted square-root irradiance and their weights. In the pixels' sampling (PROBE_SAMPLE) in two
// sums: the probes on the side of the surface its flat normal `plane` faces (their offset from the point along it above
// -kBehindMargin spacings) and those behind it; elsewhere all in the first.
struct CascadeSums {
  float4 front;
  float front_weights;
  float4 behind;
  float behind_weights;
  float off;  // the trilinear weight of the corners whose probe is off (in geometry; the tests' kShowOff)
};

// The pixels' sampling: the probes behind the surface count by a factor falling from 1 to 0 as the front's share of
// the weight rises from 0 to kFrontShare, so a probe behind a floor lights it only where nothing in front can (session
// 40: the probes below the deck's planks, through the gaps between them, drew the saw-tooth along the seams; judged by
// the G-buffer's normal-mapped normal the test blotched the planks, so by the depth's flat one). Behind means more than
// behind_margin spacings behind its plane (probes build 8, probes.hpp's Settings: build 4's 0.1 counted in front the
// probes left 7-10 cm under the ship's solar panels and deck, which drew session 42's teeth). On the pixels whose surface Kalm's test scene
// holds, nearer the reference than DDGI's every probe (the median -1.2% against -2.4%, the darkest tenth 1.056x against
// 1.054x), at a little steadiness: the probes behind averaged their noise in (relative RMS +3%, the 99.9th percentile
// +7%; build 4, docs/plan.md). Left out at the probes' own rays' hits too it was further (1.122x), so those keep every
// probe. probe_flags (the tests' key in game): kAllProbes, DDGI's every probe; kShowBehind, the share of the weight
// behind as a grey of kShowLevel.
static const float kFrontShare = 0.25;

// `visibility` false (tests: a cheaper lookup at a ray's hit, dropped): no Chebyshev test, the distance maps unread.
// `free_space` true (GatherRayAt's reach endpoint): `world` is at the end of an open ray along `n` (with `v = -n`), not
// a surface; pull `p` back along the verified-open ray instead of stepping forward into an unseen wall, don't bias probe
// weights toward `+n` (past a wall), and don't keep a 5% Chebyshev floor on probes behind a wall.
// Clamps a DDGI probe-lookup lifted point `p` (world space, lifted from `world` along `n`/`v`) against opaque static
// geometry so a hit inside a tight cavity (e.g. behind a pipe or plant facing a thin exterior bulkhead) never pokes
// `p` through a wall onto a sunlit exterior probe. Starts back along the verified-open incoming ray `v` (at most half
// of `ray_t`, never past the ray's origin) to clear the hit triangle itself.
float3 ClampProbeLift(float3 world, float3 p, float3 v, float ray_t, out bool clamped) {
  clamped = false;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float back = min(normal_bias, 0.5 * ray_t);
  const float3 start = world + pre + v * back;
  const float3 lift = (p + pre) - start;
  const float lift_len = length(lift);
  if (!(lift_len > 1e-3)) return p;
  RayDesc qray;
  qray.Origin = start;
  qray.Direction = lift / lift_len;
  qray.TMin = 0;
  qray.TMax = lift_len;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
  q.Proceed();
  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    clamped = true;
    return start - pre + qray.Direction * (0.5 * q.CommittedRayT());
  }
  return p;
}

// True when the segment from `p` (world) to `probe` (world) crosses no opaque static geometry. Used only when
// ClampProbeLift detected an adjacent wall (tight cavities behind pipes/plants), preventing 16x16 distance-map
// filtering or Chebyshev floor weights from leaking exterior sunlight through thin bulkheads.
bool ProbeLineOpen(float3 p, float3 probe) {
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 delta = probe - p;
  const float d = length(delta);
  if (!(d > 1e-3)) return true;
  RayDesc qray;
  qray.Origin = p + pre;
  qray.Direction = delta / d;
  qray.TMin = 0;
  qray.TMax = d;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
  q.Proceed();
  return q.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

CascadeSums CascadeIrradiance(uint ci, float3 world, float3 n, float3 v, float3 plane, float bright,
                              bool visibility = true, bool free_space = false, float ray_t = 1e30) {
  const Cascade c = cascades[ci];
  float3 p = free_space ? world + v * (normal_lift * c.spacing)
                        : world + (n * normal_lift + v * view_lift) * c.spacing;  // lifted off its surface
  bool clamped = false;
#if PROBE_TRACE
  if (!free_space) p = ClampProbeLift(world, p, v, ray_t, clamped);
#endif
  const float3 lattice = p / c.spacing - float3(c.origin);
  const int3 base = int3(floor(lattice));
  const float3 alpha = saturate(lattice - float3(base));
  float4 sum = 0, sum_behind = 0;
  float weights = 0, weights_behind = 0, off = 0;
  [loop] for (uint i = 0; i < 8; ++i) {
    const int3 corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
    const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
    const uint index = IndexOfCell(c, cell);
    const ProbeState s = LoadState(index);
    if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) {
      if ((s.flags & kLit) != 0 && all(s.cell == cell)) {
        const float3 tri = lerp(1 - alpha, alpha, float3(corner));
        off += tri.x * tri.y * tri.z;
      }
      continue;
    }
    const float3 probe = float3(cell) * c.spacing + s.offset;
#if PROBE_TRACE
    if (clamped && !ProbeLineOpen(p, probe)) continue;
#endif
    float weight = 1.0;
    if (!free_space) {
      const float3 to_probe = normalize(probe - world);
      const float wrap = (dot(to_probe, n) + 1) * 0.5;
      weight = wrap * wrap + 0.2;
    }
    // Chebyshev: the probe's mean distance (and its square) toward the lifted point against the point's.
    if (visibility) {
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      weight *= ProbeSees(SampleDistance(index, out_of_probe / max(distance, 1e-4)), distance / c.spacing,
                          free_space ? 1e-4 : 0.05);
    }
    weight = CrushWeight(weight);
    const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
    weight *= trilinear.x * trilinear.y * trilinear.z;
    if (ProbeOutside(s.flags, bright)) weight *= kLastResort;
    float4 light = max(SampleIrradiance(index, n), 0);
#if PROBE_TRACE  // a cut's first frame, and not its turn yet: the day's light alone, for the rest is the last shot's
    if (OnlyPart(c) && !SeenShot(s.flags) && InPart(c, cell))
      light = float4(light.rgb * (1 - saturate(light.w / max(Luminance(light.rgb), 1e-9))), 0);
#endif
    const float4 root = sqrt(light);
#if PROBE_SAMPLE  // the pixels' sampling: the two sums, behind by the flat normal
    if (dot(probe - world, plane) < -behind_margin * c.spacing) {
      sum_behind += weight * root;
      weights_behind += weight;
      continue;
    }
#endif
    sum += weight * root;
    weights += weight;
  }
  CascadeSums r;
  r.front = sum;
  r.front_weights = weights;
  r.behind = sum_behind;
  r.behind_weights = weights_behind;
  r.off = off;
  return r;
}

// The probes' irradiance over pi at a world point: the finest cascade that holds it, fading to the next over its last
// two cells; false where none does or none of their probes there is lit. A cascade's reach is measured from `centre`
// (cells, each way: half its probes less two), not from its lattice: the lattice moves by whole cells, the camera
// smoothly, and the reach stays a cell inside the lattice wherever the camera is in its cell (the plane of probes just
// scrolled in is never reached; with the lift, the 8 probes round a point within it are all inside the lattice). A
// lattice raised by z_shift cells reaches that much further up and less far down (probes build 9; ao.hlsl's RadiusAt
// measures it alike).
// `plane`: the surface's flat normal, for the pixels' sampling's probes behind it (CascadeIrradiance).
static const float kShowLevel = 2000;  // nits over pi: the share view's white

// `visibility` false (tests): no Chebyshev test. `blend` false (GatherRay's hits): the finest cascade that holds the
// point alone, no fade into the next.
bool ProbesIrradiance(float3 world, float3 n, float3 v, float3 plane, out float3 irradiance, bool visibility = true,
                      bool blend = true, bool free_space = false, float ray_t = 1e30,
                      float bright = kBrightAsk) {
  if (bright > 0) bright = BrightAt(world, n, v, free_space);
  irradiance = 0;
  float4 light = 0;
  float taken = 0;
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    if (taken >= 1) break;
    float edge = CascadeEdge(cascades[ci], world);
    if (edge < 0.5) continue;
    if (!blend) edge = 2.5;  // its whole share: the next cascade not read
    const CascadeSums r = CascadeIrradiance(ci, world, n, v, plane, bright, visibility, free_space, ray_t);
#if PROBE_SAMPLE
    const float all = r.front_weights + r.behind_weights;
    const float keep = (probe_flags & kAllProbes) != 0 || !(all > 0)
                           ? 1
                           : 1 - saturate(r.front_weights / (kFrontShare * all));
    const float weights = r.front_weights + keep * r.behind_weights;
    if (!(weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float4 root = (r.front + keep * r.behind) / weights;
    light += share * ((probe_flags & kShowOff) != 0      ? kShowLevel * r.off
                      : (probe_flags & kShowBehind) != 0 ? kShowLevel * r.behind_weights / all
                                                         : root * root);
#else  // the probes' own rays' hits: every probe in one sum (the behind sums stay 0), DDGI's
    if (!(r.front_weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float4 root = r.front / r.front_weights;
    light += share * root * root;
#endif
    taken += share;
  }
  if (!(taken > 0)) return false;
  light /= taken;
  irradiance = light.rgb;
  DayOfLight(irradiance, light.w);
  return true;
}

#if FAR_LIGHT
// The shape of the light at a world point in the open, `v` the way back from there, and how much of it falls on a
// surface facing `n`: the eight probes round it in the finest cascade that holds it, each by what it sees of the point
// (a ray's far field asks them the same way).
bool ShapeAt(float3 world, float3 v, float3 n, out LightShape shape, out float4 falls) {
  const float bright = BrightAt(world, -v, v, true);
  ShapeBlend blend = (ShapeBlend)0;
  falls = 0;
  [loop] for (uint ci = 0; ci < kCascades && !(blend.weights > 0); ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    const float3 p = world + v * (normal_lift * c.spacing), lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    [loop] for (uint i = 0; i < 8; ++i) {
      const int3 corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const float3 out_of_probe = p - (float3(cell) * c.spacing + s.offset);
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      float weight = CrushWeight(ProbeSees(moments, distance / c.spacing, 1e-4)) *
                     (trilinear.x * trilinear.y * trilinear.z);
      if (ProbeOutside(s.flags, bright)) weight *= kLastResort;
      BlendShape(blend, LoadShape(index), weight);
      falls += weight * sqrt(max(SampleIrradiance(index, n), 0));
    }
  }
  if (blend.weights > 0) {
    shape = BlendedShape(blend);
    falls /= blend.weights;
    falls *= falls;
  } else {
    shape = (LightShape)0;
  }
  return blend.weights > 0;
}
#endif

// One of a cascade's eight probes round a place, picked by its nearness with the numbers that picked the place's cell of
// the bake, or the next that can tell of it. False: none can.
bool ProbeNear(Cascade c, DayAt place, out uint index, out ProbeState s) {
  const float3 world = place.at - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  index = 0;
  s = (ProbeState)0;
  if (CascadeEdge(c, world) < 0.5) return false;
  const float bright = DayBright(place.cell);
  const float3 lattice = world / c.spacing - float3(c.origin);
  const int3 base = int3(floor(lattice));
  const bool3 far = place.near < lattice - float3(base);
  const uint first = (far.x ? 1u : 0u) | (far.y ? 2u : 0u) | (far.z ? 4u : 0u);
  [loop] for (uint i = 0; i < 8; ++i) {
    const uint corner = first ^ i;
    const int3 step = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
    const int3 cell = c.origin + clamp(base + step, int3(0, 0, 0), kDims - 1);
    index = IndexOfCell(c, cell);
    s = LoadState(index);
    if ((s.flags & (kActive | kLit)) == (kActive | kLit) && all(s.cell == cell) && !ProbeOutside(s.flags, bright))
      return true;
  }
  return false;
}

// How much daylight our scene brings to a place from the side of `d` (bake_light.hlsli): as one of the probes round it
// found. All of the open's, the most careful answer, where none can tell (the first frames after a cut).
float DayBrings(DayAt place, float3 d) {
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    uint index;
    ProbeState s;
    if (ProbeNear(cascades[ci], place, index, s)) return DayTexel(index, d);
  }
  return DayHeader().x;
}

// Fast stochastic 1-probe cascade lookup for Monte Carlo ray hits (GatherRayAt) in a SINGLE unified loop (one
// LoadState / SampleDistance / SampleIrradiance call site to keep VGPR pressure minimal): step 0 tries a corner picked
// with probability equal to its trilinear weight; step 1 retries on the front side of the dominant normal axis if step
// 0 was occluded/behind; steps 2..9 fall back to the exact 8-probe Chebyshev weighted blend (zero light leaking).
bool ProbesIrradianceStochastic(float3 world, float3 n, float3 v, inout uint state, out float3 irradiance,
                                bool free_space = false, float ray_t = 1e30, float bright = kBrightAsk) {
  irradiance = 0;
  const float r0 = Random(state), r1 = Random(state), r2 = Random(state);
  if (bright > 0) bright = BrightAt(world, n, v, free_space);
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    float3 p = free_space ? world + v * (normal_lift * c.spacing)
                          : world + (n * normal_lift + v * view_lift) * c.spacing;
    bool clamped = false;
    if (!free_space) p = ClampProbeLift(world, p, v, ray_t, clamped);
    const float3 lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    const int3 pick = int3(r0 < alpha.x ? 1 : 0, r1 < alpha.y ? 1 : 0, r2 < alpha.z ? 1 : 0);
    const float3 an = abs(n);
    const int3 front = an.x >= an.y && an.x >= an.z ? int3(n.x >= 0 ? 1 : 0, pick.y, pick.z)
                     : an.y >= an.z                 ? int3(pick.x, n.y >= 0 ? 1 : 0, pick.z)
                                                    : int3(pick.x, pick.y, n.z >= 0 ? 1 : 0);
    float4 sum = 0;
    float weights = 0;
    [loop] for (uint step = 0; step < 10; ++step) {
      int3 corner;
      if (step == 0) {
        corner = pick;
      } else if (step == 1) {
        if (free_space || all(front == pick)) continue;
        corner = front;
      } else {
        const uint i = step - 2;
        corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      }
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const bool outside = ProbeOutside(s.flags, bright);
      const float3 probe = float3(cell) * c.spacing + s.offset;
      if (step < 2 && (outside || (!free_space && dot(probe - world, n) <= 0))) continue;
      if (clamped && !ProbeLineOpen(p, probe)) continue;
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float d = distance / c.spacing;
      if (step < 2) {
        if (d <= moments.x) {
          const float4 light = max(SampleIrradiance(index, n), 0);
          irradiance = light.rgb;
          DayOfLight(irradiance, light.w);
          return true;
        }
        continue;
      }
      float weight = 1.0;
      if (!free_space) {
        const float wrap = (dot(normalize(probe - world), n) + 1) * 0.5;
        weight = wrap * wrap + 0.2;
      }
      weight = CrushWeight(weight * ProbeSees(moments, d, (free_space || clamped) ? 1e-4 : 0.05));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      weight *= trilinear.x * trilinear.y * trilinear.z;
      if (outside) weight *= kLastResort;
      sum += weight * sqrt(max(SampleIrradiance(index, n), 0));
      weights += weight;
    }
    if (weights > 0) {
      const float4 root = sum / weights;
      irradiance = root.rgb * root.rgb;
      DayOfLight(irradiance, root.w * root.w);
      return true;
    }
  }
  return false;
}

// Zero-raytrace stochastic 1-probe cascade lookup for lean SHaRC passes (cold misses & dynamic contact hits):
// identical trilinear-stochastic + 8-probe Chebyshev fallback as ProbesIrradianceStochastic without ClampProbeLift.
bool ProbesIrradianceFast(float3 world, float3 n, float3 v, inout uint state, out float3 irradiance,
                          float bright = kBrightAsk) {
  irradiance = 0;
  const float r0 = Random(state), r1 = Random(state), r2 = Random(state);
  if (bright > 0) bright = BrightAt(world, n, v, false);
  [loop] for (uint ci = 0; ci < kCascades; ++ci) {
    const Cascade c = cascades[ci];
    if (CascadeEdge(c, world) < 0.5) continue;
    const float3 p = world + (n * normal_lift + v * view_lift) * c.spacing;
    const float3 lattice = p / c.spacing - float3(c.origin);
    const int3 base = int3(floor(lattice));
    const float3 alpha = saturate(lattice - float3(base));
    const int3 pick = int3(r0 < alpha.x ? 1 : 0, r1 < alpha.y ? 1 : 0, r2 < alpha.z ? 1 : 0);
    const float3 an = abs(n);
    const int3 front = an.x >= an.y && an.x >= an.z ? int3(n.x >= 0 ? 1 : 0, pick.y, pick.z)
                     : an.y >= an.z                 ? int3(pick.x, n.y >= 0 ? 1 : 0, pick.z)
                                                    : int3(pick.x, pick.y, n.z >= 0 ? 1 : 0);
    float4 sum = 0;
    float weights = 0;
    [loop] for (uint step = 0; step < 10; ++step) {
      int3 corner;
      if (step == 0) {
        corner = pick;
      } else if (step == 1) {
        if (all(front == pick)) continue;
        corner = front;
      } else {
        const uint i = step - 2;
        corner = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
      }
      const int3 cell = c.origin + clamp(base + corner, int3(0, 0, 0), kDims - 1);
      const uint index = IndexOfCell(c, cell);
      const ProbeState s = LoadState(index);
      if ((s.flags & (kActive | kLit)) != (kActive | kLit) || any(s.cell != cell)) continue;
      const bool outside = ProbeOutside(s.flags, bright);
      const float3 probe = float3(cell) * c.spacing + s.offset;
      if (step < 2 && (outside || dot(probe - world, n) <= 0)) continue;
      const float3 out_of_probe = p - probe;
      const float distance = length(out_of_probe);
      const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
      const float d = distance / c.spacing;
      if (step < 2) {
        if (d <= moments.x) {
          const float4 light = max(SampleIrradiance(index, n), 0);
          irradiance = light.rgb;
          DayOfLight(irradiance, light.w);
          return true;
        }
        continue;
      }
      const float wrap = (dot(normalize(probe - world), n) + 1) * 0.5;
      float weight = CrushWeight((wrap * wrap + 0.2) * ProbeSees(moments, d, 0.05));
      const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
      weight *= trilinear.x * trilinear.y * trilinear.z;
      if (outside) weight *= kLastResort;
      sum += weight * sqrt(max(SampleIrradiance(index, n), 0));
      weights += weight;
    }
    if (weights > 0) {
      const float4 root = sum / weights;
      irradiance = root.rgb * root.rgb;
      DayOfLight(irradiance, root.w * root.w);
      return true;
    }
  }
  return false;
}

// The i-th of a spherical Fibonacci set of n directions.
float3 SphericalFibonacci(uint i, uint n) {
  const float phi = 6.28318531 * frac(i * 0.618033988749895);
  const float z = 1 - (2 * i + 1) / float(n);
  const float s = sqrt(saturate(1 - z * z));
  return float3(cos(phi) * s, sin(phi) * s, z);
}

// Ray `r` of an update's `rays`: a spherical Fibonacci set, turned by the update's rotation.
float3 ProbeRayDirection(uint r) {
  const float3 f = SphericalFibonacci(r, rays);
  return normalize(float3(dot(rotation[0].xyz, f), dot(rotation[1].xyz, f), dot(rotation[2].xyz, f)));
}

// Fixed ray `f` (of kFixedRays): a set that never turns, the state's.
float3 FixedRayDirection(uint f) { return SphericalFibonacci(f, kFixedRays); }

// A probe's rays in Rays: its turned rays, then its fixed ones.
uint RayStride() { return rays + kFixedRays; }

// Only work on the right scene, with a measured light level. A nonzero update word
// means an open-sky fit or the provisional room bake (gi.hlsl). Never consume first_sky.
bool ProbesWork() {
  if (Fit.Load(0) != 0) return false;
  return sky_on == 0 || SkyLevelIn.Load(12) != 0;  // Level's update count after the sky's colour
}

// The last frame's view as a Remember pass keeps it in the u9 buffer at `at` (screen_probes.hlsl's and
// reflections.hlsl's, each in its own buffer): View_TranslatedWorldToClip's rows (64 bytes), its PreViewTranslation
// (+64), its camera (+80), then at +96 the parity of the history written last, whether it was kept (`worked`: the probes
// worked that frame, so the history was written) and the view rect packed. Called once a frame after the history's
// writes: their parity turns.
void RememberView(uint at, bool worked) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint parity = WorkBuf.Load(at + 96) & 1;
  [unroll] for (uint r = 0; r < 4; ++r)
    WorkBuf.Store4(at + r * 16, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + r]));
  WorkBuf.Store3(at + 64, asuint(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz));
  WorkBuf.Store3(at + 80, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz));
  WorkBuf.Store4(at + 96, uint4(worked ? parity ^ 1 : parity, worked ? 1 : 0, rect.x | (rect.y << 16), 0));
}

// Where the last frame's view (RememberView's at `at`) saw the world point `world` (cm): its position in the view rect
// in pixels, centres at whole numbers (a bilinear base: floor, and the fraction), the point's distance from that view's
// camera, and the parity of the history written then. False when that view was not kept, had another rect, or the point
// lies behind it.
bool LastViewPixel(uint at, float3 world, out float2 f, out float expected, out uint parity) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint4 info = WorkBuf.Load4(at + 96);
  f = 0;
  expected = 0;
  parity = info.x & 1;
  if (info.y == 0 || info.z != (rect.x | (rect.y << 16))) return false;
  const float3 p = world + asfloat(WorkBuf.Load3(at + 64));  // the last frame's translated world
  const float4 c = p.x * asfloat(WorkBuf.Load4(at)) + p.y * asfloat(WorkBuf.Load4(at + 16)) +
                   p.z * asfloat(WorkBuf.Load4(at + 32)) + asfloat(WorkBuf.Load4(at + 48));
  if (!(c.w > 0)) return false;
  const float2 ndc = c.xy / c.w;
  f = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * float2(rect) - 0.5;
  expected = length(p - asfloat(WorkBuf.Load3(at + 80)));
  return true;
}

// A direction in 32 bits (the octahedron's square, 16 bits an axis): the histories' normals.
uint PackDirection(float3 d) {
  const uint2 q = uint2(saturate(OctFromDirection(d) * 0.5 + 0.5) * 65535 + 0.5);
  return q.x | (q.y << 16);
}
float3 UnpackDirection(uint v) { return DirectionFromOct(float2(v & 0xFFFFu, v >> 16) / 65535 * 2 - 1); }

// Whether a history pixel's surface is the point's (the screen probes' and the reflections' reprojection): its
// distance from the last camera (cm; 0 or less: none kept there) within kHistoryShare of the point's `expected` and
// kHistoryFloor, and its normal within 25 degrees of the point's.
static const float kHistoryShare = 0.02, kHistoryFloor = 2;
bool HistoryAgrees(float distance, float expected, float3 kept_normal, float3 n) {
  return distance > 0 && abs(distance - expected) <= kHistoryShare * expected + kHistoryFloor &&
         dot(kept_normal, n) >= 0.9;
}

// The k-th probe updated this frame: its cascade, its index within it and in the buffers, the cell it now holds. False
// where there is none: past the last of those that the picture asks (kAskedAlone).
bool UpdatedProbe(uint k, out uint ci, out uint p, out int3 cell) {
  if ((probe_flags & kAskedAlone) != 0) {
    p = State.Load(kAskedListAt + min(k, kAskedMost - 1) * 4);
    ci = min(p / kPerCascade, kCascades - 1);
    cell = CellOf(cascades[ci], SlotOf(p % kPerCascade));
    return k < min(State.Load(kAskedAt), kAskedMost);
  }
  ci = 0;
  [unroll] for (uint c = 1; c < kCascades; ++c)
    if (k >= cascades[c].update_first) ci = c;
  const Cascade c = cascades[ci];
  const uint i = (k - c.update_first) * c.period + c.phase;
  p = c.first_probe + i;
  cell = CellOf(c, SlotOf(i));
  return true;
}

// The light a ray from a surface brings back, the cascades for every bounce after the last traced one (probes.hlsl's
// Gather, screen_probes.hlsl's Trace; docs/plan.md, stage 5, "Screen probes"): into the environment alone; at a front
// face (a masked surface's back counts as one) its albedo x (the sun through a shadow ray + the lamps), and at the
// `hits`-th traced hit its albedo x the cascades' irradiance there too; between traced hits on, cosine-weighted off
// the hit's normal, the albedo the path's weight (as the reference's paths); an opaque back face ends it (inside
// geometry: no light); a miss sees the sky (`sky`: Level's colour).
// `first_t`: the first traced hit's distance (cm), -1 at a miss of the first ray. The reflections' first ray:
// `first_mask` the instances it sees (theirs: characters and props too; a character's or prop's back face is taken as
// a front, the environment's winding test not speaking for them), and `first_sky` false brings back nothing where it
// reaches the sky (they leave that sky to the composite's reflection captures).
#if GATHER_TAG
// Tests only (probes_test --pixel-tag): the ray's largest term (0 the sun at a hit, 1 the lamps at a hit, 2 the sky at
// a miss, 3 the cascades past the last hit), its luminance, the hit it came at, and for the lamps the brightest lamp's
// distance from that hit (cm).
static uint g_tag_kind = 0, g_tag_hop = 0;
static float g_tag_value = 0, g_tag_d = 0;
void TagTerm(uint kind, uint hop, float3 term, float d) {
  const float v = dot(term, float3(0.2126, 0.7152, 0.0722));
  if (v > g_tag_value) {
    g_tag_value = v;
    g_tag_kind = kind;
    g_tag_hop = hop;
    g_tag_d = d;
  }
}
#endif
// The start of a surface's rays: pull slightly toward the camera first (always inside the room and clear of our own
// flipped two-sided foliage at s.surface), then lift along s.geometric clamped short of any opaque front-facing wall
// from TMin = 0 so even 1-3 mm rivet/bevel edges cannot poke through an adjacent single-sided wall (sessions 61-62).
// `met`: the lift met such a wall. (Its rays' daylight is that of the place on this side of it: bake_light.hlsli.)
float3 SafeRayOrigin(SurfaceRays s, out bool met) {
  const float3 cam_dir = (ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface) / max(s.distance, 1e-3);
  const float3 base = s.over + cam_dir * min(0.5, 0.25 * s.bias);
  RayDesc lift;
  lift.Origin = base;
  lift.Direction = s.geometric;
  lift.TMin = 0;
  lift.TMax = s.bias;
  RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_CULL_NON_OPAQUE> q;
  q.TraceRayInline(Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_CULL_NON_OPAQUE, kStatic, lift);
  q.Proceed();
  met = q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
  g_day_from = s.geometric;
  return met ? base + s.geometric * (0.5 * q.CommittedRayT()) : base + s.geometric * s.bias;
}

float3 SafeRayOrigin(SurfaceRays s) {
  bool met;
  return SafeRayOrigin(s, met);
}

// What the camera sees through (docs/plan.md, stage 7 item 5). Our scene holds things the game's picture does not
// show over a surface it does show: a face the game culls (Kalm's paving has a second sheet 2 cm over the first with
// some of its triangles flipped), plants and litter it does not draw at that distance or cuts out with a mask we do
// not hold. The rays of the ground under them started beneath them and every one ended on them: no light and no
// floor, a black band along Kalm's flower bed (1.3% of the view's pixels under a tenth of the reference's light).
//   SeenThroughOrigin: a start over whatever of our scene the camera's own ray crosses within SEEN_THROUGH_BAND (in
//   s.bias) over the surface; false where it crosses nothing. The surface is lifted in place, by the crossing's
//   height and kSeenThroughClear cm: carried along the camera's ray it would slide tens of centimetres at a grazing
//   view, and through a wall the camera looks through from behind. Only where the place over the surface is itself
//   inside what the ray crossed from its front (the ground under a mound) the start is taken toward the crossing, as
//   far as that is open. Past the crossing SafeRayOrigin's lift for the rest of s.bias.
//   Asked for every pixel it cost 0.10 ms (Kalm) to 0.45 ms (The Hold's bar) a frame at 1080p, so it is asked where
//   something says the surface is covered (path_indirect.hlsl):
//   OpenRayOrigin, a pixel's start: where SafeRayOrigin's lift met a face within s.bias (a sheet over the surface that
//   faces it, Kalm's; or a real wall a finger off, where the camera's ray crosses nothing).
//   SeenThroughSuspect, after a ray: its first hit the environment's own opaque surface (a gather's g_first_face)
//   within the band over the surface's plane, where whatever covers the surface is (inside a mound every ray ends on
//   its back); the ray is then traced again from the start found.
#ifndef SEEN_THROUGH_BAND
#define SEEN_THROUGH_BAND 2.0
#endif
#ifndef SEEN_THROUGH_FACES
#define SEEN_THROUGH_FACES 1  // the least g_first_face that is suspect (tests: 2, back faces alone)
#endif
static const float kSeenThroughClear = 0.1;
// A gather's first hit: 0 not the environment's opaque surface (nothing, a character, a cut-out's kept texel), 1 its
// front, 2 its back.
static uint g_first_face = 0;

bool SeenThroughSuspect(SurfaceRays s, float3 origin, float3 direction, float first_t) {
  if (g_first_face < SEEN_THROUGH_FACES || first_t < 0) return false;
  const float height = dot(origin + direction * first_t - s.over, s.geometric);
  return height > -s.bias && height < SEEN_THROUGH_BAND * s.bias;
}

bool SeenThroughOrigin(SurfaceRays s, out float3 origin) {
  origin = s.over;
  const float3 cam_dir = (ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface) / max(s.distance, 1e-3);
  const float pull = min(0.5, 0.25 * s.bias);
  const float facing = dot(cam_dir, s.geometric), slope = max(facing, 0.1);
  const float reach = SEEN_THROUGH_BAND * s.bias / slope;
  if (!(reach > pull)) return false;
  RayDesc seen;
  seen.Origin = s.over + cam_dir * reach;
  seen.Direction = -cam_dir;
  seen.TMin = 0;
  seen.TMax = reach - pull;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE> through;
  through.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, seen);
  through.Proceed();
  if (through.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  const float crossing = reach - through.CommittedRayT();  // from the surface, along the camera's ray
  const float over = max(0.0, crossing * facing) + kSeenThroughClear;
  float3 base = s.over + cam_dir * pull + s.geometric * over;
  if (through.CommittedTriangleFrontFace()) {
    const float3 open = s.over + cam_dir * (crossing + kSeenThroughClear / slope);
    const float3 to_base = base - open;
    const float span = length(to_base);
    if (span > 1e-3) {
      RayDesc across;
      across.Origin = open;
      across.Direction = to_base / span;
      across.TMin = 0;
      across.TMax = span;
      RayQuery<RAY_FLAG_CULL_NON_OPAQUE> blocked;
      blocked.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, across);
      blocked.Proceed();
      if (blocked.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        base = open + across.Direction * (0.5 * blocked.CommittedRayT());
    }
  }
  origin = base;
  if (over < s.bias) {
    RayDesc lift;
    lift.Origin = base;
    lift.Direction = s.geometric;
    lift.TMin = 0;
    lift.TMax = s.bias - over;
    RayQuery<RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(Scene, RAY_FLAG_CULL_BACK_FACING_TRIANGLES | RAY_FLAG_CULL_NON_OPAQUE, kStatic, lift);
    q.Proceed();
    origin = base + s.geometric * (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.5 * q.CommittedRayT()
                                                                                 : s.bias - over);
  }
  return true;
}

// `asked`: SeenThroughOrigin was asked for this pixel (once a pixel a frame is enough).
float3 OpenRayOrigin(SurfaceRays s, out bool asked) {
  float3 origin = SafeRayOrigin(s, asked), open;
  if (asked && SeenThroughOrigin(s, open)) origin = open;
  return origin;
}

#if !NO_REACH
// The far field a ray from `origin` along `direction` takes when it meets nothing within `reach` (GatherRayAt's
// first_reach): the cascades' light at its end with the ray's direction as the normal, exactly (8 probes, Chebyshev
// weighted); false and 0 where no cascade holds that point (the ray then traced on). One function for GatherRayAt and
// PixelLightExtra's open directions (build 41).
bool FarFieldAt(float3 origin, float3 direction, float reach, out float3 far) {
  const bool ok = ProbesIrradiance(origin + direction * reach - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, direction,
                                   -direction, direction, far, true, false, true);
  if (!ok) far = 0;
  return ok;
}

// Whether GatherRayAt's first hop from `origin` along `direction` meets nothing within `reach` (the same mask, alpha
// test and end: the same answer), traced to its first hit only (PixelLightExtra's open directions, build 41).
bool FirstHopOpen(float3 origin, float3 direction, float reach, uint mask) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = 0;
  ray.TMax = min(reach, max_distance);
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  query.TraceRayInline(Scene, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics()))
      query.CommitNonOpaqueTriangleHit();
  }
  return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}
#endif
// PixelLightExtra's open directions (build 41): true, GatherRayAt's first hop, meeting nothing within its reach, adds
// nothing (no far field looked up): the caller takes the open directions' light itself.
static bool g_far_elsewhere = false;
// PixelLightExtra's closed directions (build 49): true, a first hop meeting a character or prop (its own body, with the
// contact) ends there, the light round the hit from the cascades (as at a path's last hit) in place of a second hop:
// the second hop's random direction from a body was the worst of the contact's noise on skin.
static bool g_dynamic_ends = false;
// Set by the gathers: their first hop met a character or prop.
static bool g_first_dynamic = false;
// PathIndirectChar takes a learned section's reflectance, or an unseen one's incident
// light so it can substitute a local estimate for just the neutral reflectance.
static bool g_first_learned = false;
static float3 g_first_material = 0;
// Stage 7 item 6: set by GatherRaySharcFast to the glow its first hop took off a prop that glows (FF7RT_GLOW_MIN_NITS
// on; a character's never) while glow lights are given (glow_count): a pixel's diffuse light leaves it out, the glow
// lights' light at the pixel (GlowsOverPi) in its place; what the ray serves besides (a rough reflection) keeps it.
static float3 g_first_glow = 0;

// Whether the sun is seen from `hit` past what `mask` holds within `within` cm (the characters' own shadows on
// themselves at the contact's hits, build 49).
static const float kNearShadow = 300;  // cm
bool SunSeenWithin(float3 hit, float3 n, float bias, uint mask, float within) {
  RayDesc shadow;
  shadow.Origin = hit + n * bias;
  shadow.Direction = to_sun;
  shadow.TMin = 0;
  shadow.TMax = within;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sun;
  TraceScene(sun, shadow, mask);
  return sun.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// The index of the k-th set bit of 128 (k counted from 0; k below countbits of them all).
uint NthSetBit(uint4 bits, uint k) {
  [unroll] for (uint w = 0; w < 4; ++w) {
    const uint c = countbits(bits[w]);
    if (k < c) {
      uint word = bits[w];
      [loop] for (; k > 0; --k) word &= word - 1;
      return w * 32 + firstbitlow(word);
    }
    k -= c;
  }
  return 0;
}

// The bounce cache (bounce_cache.hlsli) in the RR form's diffuse rays (PixelLight, PixelLightExtra, PathIndirect) and
// its own update. Excluded from reflections (REFLECT_RR / REFLECT_RR_CHAR and PathIndirect's glossy specular rays):
// reflecting slowly updating voxel cells on glossy floors/stairs caused slow boiling.
#if (PROBE_PIXEL || PROBE_PIXEL_EXTRA || PATH_INDIRECT_BASE || PATH_INDIRECT_SPEC || PATH_INDIRECT_CHAR || SHARED_GLOSSY || BOUNCE_UPDATE || MOVING_UPDATE) && !GATHER_TAG
#define BOUNCE_CACHE 1
#endif
#if BOUNCE_CACHE || BOUNCE_CLEAR || BOUNCE_BEGIN || BOUNCE_LIST || BOUNCE_EMISSIVE || BOUNCE_EMISSIVE_READ
#include "bounce_cache.hlsli"
#endif
// And the light on what moves, where the pixels' rays meet it.
#define MOVING_CELLS (PATH_INDIRECT_BASE || PATH_INDIRECT_CHAR || MOVING_UPDATE || BOUNCE_CLEAR || BOUNCE_BEGIN)
#if MOVING_CELLS
#include "moving_cells.hlsli"
#endif

float3 ClampEmissive(float3 em, float cap) {
  const float peak = max(em.r, max(em.g, em.b));
  return peak > cap ? em * (cap / peak) : em;
}

// A surface point's rays' start `bias` off it along its normal, clamped short of any opposing wall within `bias`, so
// a point on the back of pipes/trim facing a thin exterior bulkhead never starts its rays on the exterior side of the
// wall (the bounce cache's update and a pixel ray's hit with no cell's light).
float3 WallSafeOrigin(float3 at, float3 normal, float bias) {
  float3 origin = at + normal * bias;
  const float start_off = min(0.05, 0.25 * bias);
  const float span = max(0.0, bias - start_off);
  if (span > 1e-3) {
    RayDesc qray;
    qray.Origin = at + normal * start_off;
    qray.Direction = normal;
    qray.TMin = 0;
    qray.TMax = span;
    RayQuery<RAY_FLAG_CULL_NON_OPAQUE> q;
    q.TraceRayInline(Scene, RAY_FLAG_CULL_NON_OPAQUE, kStatic, qray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) origin = qray.Origin + normal * (0.5 * q.CommittedRayT());
  }
  return origin;
}

// How far over a ray's hit its own rays start, to the light and on: over our copy of the environment as far as over the
// picture's surfaces; over a character or a prop, which our scene has as the game draws it, next to nothing. From 3 cm
// off the inner side of a collar they began inside the neck, and had the light behind it. (Off strands as far as off
// the environment: those beside them do not shade them, whose colour is that of all of them.)
float HitLift(float3 hit, float3 camera, bool drawn) {
  const float distance = length(hit - camera);
  return drawn ? CloseLift(normal_bias, normal_scale, distance) : normal_bias + normal_scale * distance;
}

#if FAR_LIGHT
// Set by GatherRaySharcFast where it is to leave the light at its reach to the caller: its first hop met nothing before.
static bool g_first_open = false;
#endif

#if PATH_INDIRECT_BASE || PATH_INDIRECT_CHAR || GATHER_CACHED
// Cached lighting at static hits, with optional far-field lookup and metallic continuation.
// `through_hair`: a body's rays (surface_rays.hlsli's BodyPixel), of which each card of hair on their way lets its share
// go on, as it does of a light (hair_light.hlsli): the light round the head reaches into its hair and the skin under it.
// `leave_far`: nothing is added for a ray that gets to its reach (g_first_open: far_light.hlsli).
// `own_hair`: the cards nearer than this many cm let it on whole (a hair's own: far_light.hlsli's kOwnHair).
float3 GatherRaySharcFast(float3 origin, float3 direction, float3 sky, inout uint state, out float first_t,
                          uint first_mask, bool first_sky, float emissive_cap, bool allow_metal_bounce,
                          float first_reach = 0.0, float dynamic_reach = 0.0, bool through_hair = false,
                          bool leave_far = false, float own_hair = 0.0) {
  const float hair_lets = through_hair ? float((probe_flags >> kHairLetsShift) & 0xFFu) * (1.0 / 255.0) : 0.0;
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  g_first_dynamic = false;
  g_first_face = 0;
  g_first_glow = 0;
#if FAR_LIGHT
  g_first_open = false;
#endif
  float reach = first_reach;
  uint max_hops = 1;
  bool by_rays = false;         // a hit lit by rays of its own (below): once a path
  uint later_mask = kStatic;    // what the rays after the first meet
  float3 grey = 0, before = 0;  // that hit's colour where none is learned yet, and the light found up to it
  DayAt here = DayPlace(origin, DayFrom(direction), state);  // where the ray starts, for the daylight it brings there
  float on = g_day_shown;                                    // and what the places before let on of it
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
#if NO_REACH
    ray.TMax = max_distance;
#else
    // The probes only see static geometry. Keep the same lookup distance, but look for a closer
    // moving surface even beyond it. One closest-hit query keeps a wall in front of a character opaque.
    ray.TMax = reach > 0.0 ? min(max(reach, dynamic_reach), max_distance) : max_distance;
#endif
    RayQuery<RAY_FLAG_NONE> query;
    // (The bounce of a moving hit takes leaves, hair and torn cloth as solid: it passes them all over a character, and
    // asking each costs a tenth of the pass. Under the trees of a promenade 0.3% of a face's bounced light, in a cabin
    // none: docs/recon.md, "Cut-out clothes are mostly whole".)
    query.TraceRayInline(Scene, h != 0 && g_first_dynamic ? RAY_FLAG_FORCE_OPAQUE : RAY_FLAG_NONE,
                         h == 0 ? first_mask : later_mask, ray);
    float masked_t = -1, strand_t = -1;
    while (query.Proceed()) {
      bool cloth = false;
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics(), cloth)) {
        if (hair_lets > 0 && h == 0 && StrandsAt(query.CandidateInstanceContributionToHitGroupIndex(), cloth) &&
            (query.CandidateTriangleRayT() < own_hair || Random(state) < hair_lets))
          continue;
        masked_t = query.CandidateTriangleRayT();
        strand_t = cloth ? -1 : masked_t;
        query.CommitNonOpaqueTriangleHit();
      }
    }
#if !NO_REACH
    bool use_far = query.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
    if (!use_far && reach > 0.0)
      use_far = query.CommittedRayT() > reach && query.CommittedInstanceIndex() < environment_instances;
    if (use_far && reach > 0.0 && reach < max_distance) {
#if FAR_LIGHT
      if (leave_far) {
        g_first_open = true;
        break;
      }
#endif
      float3 far;
      if (FarFieldAt(origin, direction, reach, far)) {
        const float day = g_day;
        radiance += weight * far * DayThroughFar(here, on, direction, Luminance(far), day);
        break;
      }
      reach = 0.0;
      h -= 1u;
      continue;
    }
#endif
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (h > 0 || first_sky)) radiance += weight * SkyShare(direction) * sky * DaySky(here, on, direction, sky);
      break;
    }
    const float t = query.CommittedRayT();
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    if (h == 0) {
      first_t = t;
      g_first_dynamic = !env_hit;
      g_first_face = env_hit && t != masked_t ? (query.CommittedTriangleFrontFace() ? 1u : 2u) : 0u;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && env_hit) break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float3 normal = HitNormal(query, ray.Direction);
    float3 hit_base;
    float hit_metal;
    bool learned;
    const float3 albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                          query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                                          hit_base, hit_metal, learned);
    if (!env_hit && h == 0) {
      g_first_learned = learned;
      g_first_material = albedo;
    }
    const DayAt there = DayPlace(hit, DayMet(normal, direction, t), state);
    float3 irr = 0, em = 0;
    const bool bounces = (probe_flags & kOneBounce) == 0;
    bool lit = false, own_rays = false;  // irr is the light at the hit; or the hit takes rays of its own to find it
    if (env_hit) {
      lit = BounceCacheOn() && BounceLight(hit, normal, state, irr, em, !by_rays);
      own_rays = !lit && !by_rays && bounces && BounceCacheOn() && (bounce_flags & kBounceMissCascades) == 0 &&
                 !(allow_metal_bounce && h == 0 && hit_metal > 0.20);
    } else if (h == 0) {
#if MOVING_CELLS
      lit = bounces && MovingLight(query, hit, normal, t == strand_t, length(hit - camera), state, irr);
#endif
      own_rays = bounces && !lit;
      if (emissive_cap > 0.0) {
        em = HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex());
        if (glow_count != 0 && (query.CommittedInstanceContributionToHitGroupIndex() & 1u) == 0 &&
            dot(em, float3(0.2126, 0.7152, 0.0722)) >= FF7RT_GLOW_MIN_NITS)
          g_first_glow = weight * ClampEmissive(em, emissive_cap);
      }
    }
    const float cells_day = g_day;  // (what the cell's light has of the day)
    if (own_rays) {
      // Two kinds of hit are lit as the cache's update lights a cell (probes.hlsl, BounceUpdate): the sun, the lamps and
      // the glow lights at it now, its bounce by one more hop of this loop, a cosine ray.
      // One with no cell's light (one claimed this frame: a place first seen; one ray in 10,000 once the cache has the
      // view). The next hit gives its cell's light, read and never claimed (the cascades' where it has none). The
      // cascades in its place were no cell's light: a dark cell's twice and more, a lit one's a third (they leave its
      // direct light out), and Ray Reconstruction kept the frame a view first took them in its history (docs/plan.md,
      // "Fresh history"). In this loop, not a gather of its own: GatherRayAt's call doubled the pass's code.
      // And a character, a prop or the set of a ride whose cell has no light yet (moving_cells.hlsli). The cascades know
      // nothing of what moves: inside a flying cabin they hold the daylight outside it, on every wall.
      by_rays = true;
      const uint mask = env_hit ? kStatic : first_mask;
      const float3 diffuse = albedo + hit_base * (hit_metal * 0.65);
      const float bias = HitLift(hit, camera, !env_hit && t != strand_t);
      const float3 at = env_hit ? WallSafeOrigin(hit, normal, bias) : hit + normal * bias;
      float3 direct = SunToward(there, normal);
      if (any(direct > 0) && !SunSeen(at, normal, 0.0, mask)) direct = 0;
      if (!env_hit && any(direct > 0)) direct *= SunOnMoving(hit);
      if (any(direct > 0)) direct *= DaySun(there, normal, Luminance(diffuse * direct));
      const float3 of_day = direct;
      // (At the hit, their shadow rays from the lifted origin, as the update's: probes.hlsl, BounceUpdate.)
      direct += LampsOverPiStochastic(hit, normal, dot(at - hit, normal), mask, pre, state);
      direct += GlowsOverPi(hit, normal, at, mask, pre, true, state);
      if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      if (!env_hit && !learned) {
        grey = max(diffuse, 1e-3);
        before = radiance;
      }
      radiance += weight * diffuse * direct * DayThrough(here, on, direction, Luminance(diffuse * direct),
                                                         DayOf(diffuse * direct, diffuse * of_day));
      weight *= diffuse;
      DayGoesOn(here, direction, DayGives(there, normal, Luminance(diffuse)), on);
      here = there;
      float3 tb, bb;
      Basis(normal, tb, bb);
      const float u = Random(state), v = 2 * kPi * Random(state);
      direction = normalize(sqrt(u) * cos(v) * tb + sqrt(u) * sin(v) * bb + sqrt(max(0.0, 1 - u)) * normal);
      origin = at;
      reach = 0.0;
      later_mask = mask;
      max_hops = h + 2u;
      continue;
    }
    if (!lit && bounces) ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr, DayBright(there.cell));
    irr *= DayThrough(here, on, direction, Luminance((albedo + hit_base * (hit_metal * 0.65)) * irr),
                      lit ? cells_day : any(irr > 0) ? g_day : 0.0);
    if (!env_hit) {
      if (h > 0) irr *= kHemmedIn;
      if (h == 0 && !learned) g_first_material = irr;
    }
    if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
    if (allow_metal_bounce && h == 0 && env_hit && hit_metal > 0.20) {
      radiance += weight * albedo * irr;
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        const float bias = HitLift(hit, camera, false);
        weight *= hit_base * hit_metal;
        DayGoesOn(here, direction, DayGives(there, r2, Luminance(hit_base * hit_metal)), on);
        here = there;
        origin = hit + normal * bias;
        direction = r2;
        reach = 0.0;
        max_hops = 2;
        continue;
      }
    }
    // Preserve warm/colored bounce energy off metallic surfaces on diffuse & 2nd-hop hits instead of crushing to black.
    radiance += weight * (albedo + hit_base * (hit_metal * 0.65)) * irr;
    break;
  }
  if (any(grey > 0)) g_first_material = max(0, radiance - before) / grey;
  if (!all(isfinite(radiance))) g_first_glow = 0;
  return all(isfinite(radiance)) ? radiance : 0;
}
#endif

#if PATH_INDIRECT_SPEC || SHARED_GLOSSY
// The field is baked from static rays. At a moving hit, sample one cosine direction to see
// whether the field reaches it. If another moving surface intervenes, use the light that
// surface reflects instead. A closer static wall is already in the field and takes priority.
// Keep this draw independent of the random sequence used for the next sample.
float3 MovingBounce(float3 hit, float3 normal, float bias, float3 pre, uint mask, uint state, float3 open_light) {
  float3 tangent, bitangent;
  Basis(normal, tangent, bitangent);
  const float u = Random(state), phi = 2.0 * kPi * Random(state);
  RayDesc ray;
  ray.Origin = hit + normal * bias;
  ray.Direction = sqrt(u) * (cos(phi) * tangent + sin(phi) * bitangent) + sqrt(1.0 - u) * normal;
  ray.TMin = 0;
  ray.TMax = min(max_distance, kMovingReach);
  RayQuery<RAY_FLAG_NONE> q;
  TraceScene(q, ray, mask);
  if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT && q.CommittedInstanceIndex() >= environment_instances) {
    const float3 p = ray.Origin + ray.Direction * q.CommittedRayT();
    const float3 n = HitNormal(q, ray.Direction);
    const float3 albedo = HitAlbedoFast(q.CommittedInstanceID(), q.CommittedGeometryIndex(), q.CommittedPrimitiveIndex(),
                                       q.CommittedTriangleBarycentrics());
    float3 irradiance;
    ProbesIrradianceFast(p - pre, n, -ray.Direction, state, irradiance);
    return albedo * irradiance * kHemmedIn;
  }
  return open_light;
}

// Glossy reflections. Keep the static field on the environment and the metallic continuation.
float3 GatherRayDirectSpec(float3 origin, float3 direction, float3 sky, inout uint state, out float first_t,
                           uint first_mask, bool first_sky, float emissive_cap, bool static_only) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  uint max_hops = 1;
  // Tests (the add-on's pt_debug, addon_state.hpp): 4 a hit is a diffuse surface alone, as the tests' references'
  // hits are (no reflection off a metal on from it, none of a metal's colour in what it gives back); 64 no bounced
  // light at the first hit (with 0 and the reference, the measure of the note at the first hop below).
#if PATH_INDIRECT_SPEC
  const bool lambert_hits = (samples_pitch & 4u) != 0;
  const bool omit_bounce = (samples_pitch & 64u) != 0;
#else
  const bool lambert_hits = false, omit_bounce = false;
#endif
  DayAt here = DayPlace(origin, DayFrom(direction), state);  // where the ray starts, for the daylight it brings there
  float on = g_day_shown;                                    // and what the places before let on of it
  g_first_face = 0;
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
    ray.TMax = max_distance;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(Scene, RAY_FLAG_NONE, h == 0 ? first_mask : kStatic, ray);
    float masked_t = -1;
    while (query.Proceed()) {
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
        masked_t = query.CandidateTriangleRayT();
        query.CommitNonOpaqueTriangleHit();
      }
    }
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (h > 0 || first_sky)) radiance += weight * SkyShare(direction) * sky * DaySky(here, on, direction, sky);
      break;
    }
    const float t = query.CommittedRayT();
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    if (h == 0) {
      first_t = t;
      g_first_face = env_hit && t != masked_t ? (query.CommittedTriangleFrontFace() ? 1u : 2u) : 0u;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && env_hit) break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float bias = HitLift(hit, camera, !env_hit && t != masked_t);
    const float3 normal = HitNormal(query, ray.Direction);
    const DayAt there = DayPlace(hit, DayMet(normal, direction, t), state);
    float3 hit_base;
    float hit_metal;
    const float3 albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                          query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(),
                                          hit_base, hit_metal);
    // 2nd hop (metallic reflection continuation): fast SHaRC / DDGI lookup avoids doubling shadow rays.
    if (h > 0) {
      float3 irr = 0, em = 0;
      if (env_hit && BounceCacheOn()) {
        if (!BounceLight(hit, normal, state, irr, em) && (probe_flags & kOneBounce) == 0)
          ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr, DayBright(there.cell));
      } else if ((probe_flags & kOneBounce) == 0) {
        ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, irr, DayBright(there.cell));
      }
      const float3 given = (albedo + hit_base * (hit_metal * 0.65)) * irr;
      radiance +=
          weight * given * DayThrough(here, on, direction, Luminance(given), any(irr > 0) ? g_day : 0.0);
      if (emissive_cap > 0.0 && any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      break;
    }
    // 1st hop: spatially independent direct sun + RIS-16 lamps + rock-steady DDGI bounce (zero SHaRC pulsing!).
    const bool moving = !env_hit && !static_only && (first_mask & kDynamic) != 0;
    const uint shadow_mask = moving ? first_mask : kStatic;
    float3 sun = SunToward(there, normal);
    if (any(sun > 0) && !SunSeen(hit, normal, bias, shadow_mask)) sun = 0;
    if (!env_hit && any(sun > 0)) sun *= SunOnMoving(hit);
    if (any(sun > 0)) sun *= DaySun(there, normal, Luminance(albedo * sun));
    const float3 lamps = LampsOverPiStochastic(hit, normal, bias, shadow_mask, pre, state);
    // The cascades' light read on a surface is the light in the open air in front of it: at these hits 1.2 times
    // (Kalm), 1.4 times (The Hold's bar and deck) and 1.8 times (the market) the bounced light of the tests'
    // reference, the reflections 4% to 15% over it (docs/plan.md, stage 7 item 5). Left so: the reference's hits are
    // diffuse surfaces alone, and against the game's own picture our reflections are no brighter for it (through Ray
    // Reconstruction the bar's glossy surfaces 0.96 of the game's, the deck's 0.92, Kalm's 1.02); by 0.7 they matched
    // the reference within 2% and took Cloud's sword in the bar from 0.70 of the game's to 0.51. The cache holds the
    // right amount and pulses in a reflection (commit 620e1dc); one more ray from the hit (100 cm: the cache where it
    // ends, the cascades in the open past it) came within 5% for 0.3 ms a frame.
    float3 bounced = 0;
    float bounced_day = 0;
    if ((probe_flags & kOneBounce) == 0 && !omit_bounce) {
      if (ProbesIrradianceFast(hit - pre, normal, -ray.Direction, state, bounced, DayBright(there.cell)))
        bounced_day = g_day;
      if (moving) bounced = MovingBounce(hit, normal, bias, pre, first_mask, Hash(state ^ 0x19B53A91u), bounced);
    }
    const float3 bounce_alb = env_hit || lambert_hits ? albedo : (albedo + hit_base * (hit_metal * 0.65));
    bounced = SeenLight(bounced, here, there, normal, !env_hit, bounced_day);
    const float3 given = bounce_alb * (sun + lamps + bounced);
    const float through = DayThrough(here, on, direction, Luminance(given),
                                     DayOf(given, bounce_alb * (sun + bounced * bounced_day)));
    radiance += weight * bounce_alb * (sun + lamps + bounced * SeenLift()) * through;
    if (emissive_cap > 0.0) {
      if (!env_hit) {
        radiance += weight * ClampEmissive(HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex()),
                                           emissive_cap);
      } else if (BounceCacheOn()) {
        const float3 em = BounceEmissiveReadOnly(hit, normal, state);
        if (any(em > 0.0)) radiance += weight * ClampEmissive(em, emissive_cap);
      }
    }
    if (env_hit && hit_metal > 0.20 && !lambert_hits) {
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        weight *= hit_base * hit_metal;
        DayGoesOn(here, direction, DayGives(there, r2, Luminance(hit_base * hit_metal)), on);
        here = there;
        origin = hit + normal * bias;
        direction = r2;
        max_hops = 2;
        continue;
      }
    }
    break;
  }
  return all(isfinite(radiance)) ? radiance : 0;
}
#endif

// `first_reach` above 0 (the RR form's characters, docs/plan.md, stage 6, "The characters' far field"): the first ray
// traced that far only; past it, nothing met, the light from the cascades at its end with the ray's direction as the
// normal (what arrives from round that direction, averaged over their many rays: no rare bright ray), or, where no
// cascade holds that point, the ray traced on.
// `g_gathered_free`: how much of what it gives is not the day's (nits; the bounce cache's update keeps it).
static float g_gathered_free = 0;
float3 GatherRayAt(float3 origin, float start, float3 direction, uint hits, float3 sky, inout uint state,
                   out float first_t, out float3 first_normal, uint first_mask = kStatic, bool first_sky = true,
                   float first_reach = 0, uint diag_skip = 0, bool exact_far = false, float emissive_cap = 0,
                   bool use_bounce_cache = true, bool allow_metal_bounce = false) {
#if GATHER_TAG
  g_tag_kind = 0;
  g_tag_hop = 0;
  g_tag_value = 0;
  g_tag_d = 0;
#endif
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 weight = 1, radiance = 0;
  first_t = -1;
  first_normal = -direction;
  g_first_dynamic = false;
  float reach = first_reach;
  uint max_hops = hits;
  DayAt here = DayPlace(origin, DayFrom(direction), state);  // where the ray starts, for the daylight it brings there
  float on = g_day_shown;                                    // and what the places before let on of it
  g_gathered_free = 0;
  for (uint h = 0; h < max_hops; ++h) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = start;
#if NO_REACH
    ray.TMax = max_distance;
#else
    ray.TMax = reach > 0 ? min(reach, max_distance) : max_distance;
#endif
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(Scene, RAY_FLAG_NONE, h == 0 ? first_mask : kStatic, ray);
    float masked_t = -1;
    while (query.Proceed()) {
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                           query.CandidateTriangleBarycentrics())) {
        masked_t = query.CandidateTriangleRayT();
        query.CommitNonOpaqueTriangleHit();
      }
    }
#if !NO_REACH
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && reach > 0 && reach < max_distance) {
      if ((diag_skip & 8u) != 0) break;
      float3 far;
      // Exact 8-probe sqrt-blended Chebyshev far-field on characters & detail (PixelLightExtra + ReflectRrChar):
      // eliminates 1-probe stochastic spikes beside bright wall-lantern / window probes (11x less skin flare light,
      // 10x less character flare light) while environment passes (NO_REACH=1) keep the fast 1-probe stochastic path.
      if (h == 0 && g_far_elsewhere) break;
      const bool ok_far = FarFieldAt(origin, direction, reach, far);
      if (ok_far) {
        const float day = g_day;
        radiance += weight * far * DayThroughFar(here, on, direction, Luminance(far), day);
        g_gathered_free += Luminance(weight * far) * (1 - day);
        break;
      }
      reach = 0;  // no cascade there: retrace this hop to full max_distance
      h -= 1u;    // (the loop's ++h retries the same hop h)
      continue;
    }
#endif
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      if (sky_on != 0 && (diag_skip & 4u) == 0 && (h > 0 || first_sky))
        radiance += weight * SkyShare(direction) * sky * DaySky(here, on, direction, sky);
#if GATHER_TAG
      if (sky_on != 0 && (diag_skip & 4u) == 0 && (h > 0 || first_sky)) TagTerm(2, h, weight * SkyShare(direction) * sky, 0);
#endif
      break;
    }
    const float t = query.CommittedRayT();
    if (h == 0) {
      first_t = t;
      g_first_dynamic = query.CommittedInstanceIndex() >= environment_instances;
    }
    if (!query.CommittedTriangleFrontFace() && t != masked_t && query.CommittedInstanceIndex() < environment_instances)
      break;
    const float3 hit = ray.Origin + ray.Direction * t;
    const float bias = normal_bias + normal_scale * length(hit - camera);
    const bool env_hit = query.CommittedInstanceIndex() < environment_instances;
    // Full-Irradiance SHaRC (NVIDIA SHaRC / RTXGI 2.0): on environment hits when SHaRC is enabled, read converged
    // incoming irradiance `(sun + lamps + multi-bounce) / pi` in one 8 B hash lookup and multiply by the hit
    // triangle's crisp albedo — eliminating secondary sun shadow rays, lamp scans, and lamp shadow rays across
    // the ENTIRE 32-lane warp (zero SIMT fallback divergence: rare cold misses claim the cell and use DDGI for 1 frame).
    float3 normal, albedo;
    float3 hit_base = kNeutralAlbedo;
    float hit_metal = 0.0;
    bool traced_on = false;  // (the update's first hop) no cell's light at the hit: lit below, one hop more
#if BOUNCE_CACHE
    if ((use_bounce_cache || h > 0) && BounceCacheOn() && env_hit && diag_skip == 0) {
      normal = HitNormal(query, ray.Direction);
      albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                               query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), hit_base,
                               hit_metal);
      float3 cached_irr = 0, cached_em = 0;
      const bool cached = BounceLight(hit, normal, state, cached_irr, cached_em);
#if BOUNCE_UPDATE
      // The update's ray meets no cell with light: the hit lit as a traced path lights it (its sun, lamps and glow
      // lights, below) and one hop on, the cache read there, as SHaRC's paths go on past a cell not yet learnt. The
      // cascades in its place are no cell's light (docs/plan.md, "Fresh history": a dark cell's twice and more, a
      // lit one's a third, its direct light theirs to leave out), and a new cell kept them in its mean a second.
      traced_on = !cached && h == 0 && (bounce_flags & (kBounceMissCascades | kBounceUpdateMissCascades)) == 0;
#endif
      if (!traced_on) {
        if (!cached) {
          // Cold cell (claimed above for next frame's BounceUpdate): fall back to DDGI irradiance instead of
          // launching secondary shadow rays so 100% of environment SHaRC warps stay warp-coherent on the 1-ray fast
          // path.
          if ((probe_flags & kOneBounce) == 0)
            ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, cached_irr, false, t);
        }
        const DayAt there = DayPlace(hit, DayMet(normal, direction, t), state);
        const float3 given = (allow_metal_bounce ? albedo : (albedo + hit_base * (hit_metal * 0.65))) * cached_irr;
        const float day = any(given > 0) ? g_day : 0.0;
        radiance += weight * given * DayThrough(here, on, direction, Luminance(given), day);
        g_gathered_free += Luminance(weight * given) * (1 - day);
        if (emissive_cap > 0.0 && any(cached_em > 0.0)) {
          const float3 glow = weight * ClampEmissive(cached_em, emissive_cap);
          radiance += glow;
          g_gathered_free += Luminance(glow);
        }
        if (h == 0) first_normal = normal;
        // Phase 3: 2nd-bounce specular continuation when a reflection ray hits a metallic environment surface (brass
        // railings, chrome trim, mirrors, steel hulls) so reflected metals gleam instead of turning pitch black.
        if (allow_metal_bounce && h == 0 && hit_metal > 0.20) {
          const float3 r2 = reflect(ray.Direction, normal);
          if (dot(r2, normal) > 0.0) {
            weight *= hit_base * hit_metal;
            DayGoesOn(here, direction, DayGives(there, r2, Luminance(hit_base * hit_metal)), on);
            here = there;
            origin = hit + normal * bias;
            direction = r2;
            start = 0;
            reach = 0;
            max_hops = max(max_hops, 2u);
            continue;
          }
        }
        break;
      }
      max_hops = max(max_hops, h + 2u);
    }
#endif
    // A first hop's hit on a character or prop (the contact's, builds 48-49; the reflections' of characters) has its
    // sun and lamps shadowed by what that hop meets too: a body shades itself (the inside of an arm, under a hat's
    // brim), where the environment alone lit every face of it turned to the sun (build 49). The sun's by the
    // environment as before and the characters and props within kNearShadow apart (the whole ray against them cost
    // 0.35 ms on 8760).
    const uint shadow_mask = h == 0 && !env_hit ? first_mask : kStatic;
    normal = HitNormal(query, ray.Direction);
    albedo = HitMaterialFast(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                             query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics(), hit_base,
                             hit_metal);
    const DayAt there = DayPlace(hit, DayMet(normal, direction, t), state);
    float3 sun = (diag_skip & 1u) == 0 ? SunToward(there, normal) : 0;
    if (any(sun > 0) && !SunSeen(hit, normal, bias, kStatic)) sun = 0;
    if (shadow_mask != kStatic && any(sun > 0) && !SunSeenWithin(hit, normal, bias, shadow_mask & ~kStatic, kNearShadow))
      sun = 0;
    if (!env_hit && any(sun > 0)) sun *= SunOnMoving(hit);
    if (any(sun > 0)) sun *= DaySun(there, normal, Luminance(albedo * sun));
#if GATHER_TAG
    bool marked = false;
    const float3 lamps = (diag_skip & 2u) != 0 ? 0 : LampsOverPi(hit, normal, bias, shadow_mask, pre, marked);
#else
#if BOUNCE_CACHE
    const bool hop_lamps = !traced_on || (bounce_flags & kBounceHopNoLamps) == 0;
    const bool hop_glows = traced_on && (bounce_flags & kBounceHopNoGlows) == 0;
#else
    const bool hop_lamps = true, hop_glows = false;
#endif
    float3 lamps =
        (diag_skip & 2u) != 0 || !hop_lamps ? 0 : LampsOverPiStochastic(hit, normal, bias, shadow_mask, pre, state);
    if (hop_glows) lamps += GlowsOverPi(hit, normal, hit + normal * bias, kStatic, pre, true, state);
#endif
    const float3 lit = albedo * (sun + lamps);
    radiance += weight * lit * DayThrough(here, on, direction, Luminance(lit), DayOf(lit, albedo * sun));
    g_gathered_free += Luminance(weight * albedo * lamps);
    if (h == 0 && emissive_cap > 0 && !env_hit) {
      radiance += weight * ClampEmissive(HitEmissive(query.CommittedInstanceID(), query.CommittedGeometryIndex()),
                                         emissive_cap);
    }
#if BOUNCE_CACHE || BOUNCE_EMISSIVE_READ
    if (h == 0 && emissive_cap > 0 && env_hit && BounceCacheOn()) {
      const float3 em = BounceEmissiveReadOnly(hit, normal, state);
      if (any(em > 0.0)) {
        const float3 glow = weight * ClampEmissive(em, emissive_cap);
        radiance += glow;
        g_gathered_free += Luminance(glow);
      }
    }
#endif
#if GATHER_TAG
    TagTerm(0, h, weight * albedo * sun, 0);
    TagTerm(1, h, weight * albedo * lamps, g_tag_lamp_d);
#endif
    if (h == 0) first_normal = normal;
    if (allow_metal_bounce && h == 0 && env_hit && hit_metal > 0.20) {
      const float3 r2 = reflect(ray.Direction, normal);
      if (dot(r2, normal) > 0.0) {
        if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0 && any(albedo > 0.0)) {
          float3 b_diff = 0;
          if (ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, b_diff, false, t,
                                         DayBright(there.cell))) {
            float day = g_day;
            const float3 seen = albedo * SeenLight(b_diff, here, there, normal, false, day);
            radiance += weight * seen * (SeenLift() * DayThrough(here, on, direction, Luminance(seen), day));
            g_gathered_free += Luminance(weight * seen) * (1 - day);
          }
        }
        weight *= hit_base * hit_metal;
        DayGoesOn(here, direction, DayGives(there, r2, Luminance(hit_base * hit_metal)), on);
        here = there;
        origin = hit + normal * bias;
        direction = r2;
        start = 0;
        reach = 0;
        max_hops = max(max_hops, 2u);
        continue;
      }
    }
    weight *= albedo;
    DayGoesOn(here, direction, DayGives(there, normal, Luminance(albedo)), on);
    if (h + 1 == max_hops || (h == 0 && g_dynamic_ends && !env_hit)) {
      float3 bounced = 0;
      g_day = 0;
      // The finest cascade that holds the hit alone, no fade into the next (2026-11-23, docs/plan.md "Trace's parts"):
      // as near the reference or nearer (the market's covered places 1.027x against 1.032x with two traced hits,
      // 1.078x against 1.100x with one), 0.03-0.04 ms a pass cheaper, its seam a frame below the cascades' own steps.
#if GATHER_TAG
      if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0)
        ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, false);
#else
      if ((probe_flags & kOneBounce) == 0 && (diag_skip & 8u) == 0) {
#if !NO_REACH
        if (first_reach > 0)
          ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced, true, false, false, t);
        else
#endif
          ProbesIrradianceStochastic(hit - pre, normal, -ray.Direction, state, bounced, false, t,
                                     DayBright(there.cell));
      }
#endif
      float day = g_day;
      bounced = SeenLight(bounced, here, there, normal, !env_hit, day);
      radiance += weight * bounced * (SeenLift() * DayKeeps(day, on));
      g_gathered_free += Luminance(weight * bounced) * (1 - day);
#if GATHER_TAG
      TagTerm(3, h, weight * bounced, 0);
#endif
      break;
    }
    here = there;
    const float u = Random(state), v = 2 * kPi * Random(state);
    float3 tb, bb;
    Basis(normal, tb, bb);
    direction = normalize(sqrt(u) * cos(v) * tb + sqrt(u) * sin(v) * bb + sqrt(max(0.0, 1 - u)) * normal);
    origin = hit + normal * bias;
    start = 0;
  }
  return all(isfinite(radiance)) ? radiance : 0;
}

float3 GatherRay(float3 origin, float start, float3 direction, uint hits, float3 sky, inout uint state,
                 float first_reach = 0) {
  float first_t;
  float3 first_normal;
  return GatherRayAt(origin, start, direction, hits, sky, state, first_t, first_normal, kStatic, true, first_reach);
}

#endif  // FF7RT_PROBES_COMMON_HLSLI
