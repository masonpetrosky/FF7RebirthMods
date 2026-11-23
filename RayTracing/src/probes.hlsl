// Stage 5's light (docs/plan.md, stage 5, "Step 2, revised after session 37"): dynamic irradiance probes, DDGI's
// (Majercik et al. 2019, "Dynamic Diffuse Global Illumination with Ray-Traced Irradiance Fields"; 2021, "Scaling
// Probe-Based Real-Time Dynamic Global Illumination for Production"), the real-time form of the game's own probe bake.
// Three cascades of kDims probes round the camera (src/probes.cpp places them: each cascade's lattice starts at the
// cell `origin`, cells `spacing` apart in world space; a probe's storage slot is its cell modulo kDims, so the lattice
// scrolls with the camera and only the probes scrolled in start afresh: a probe's state names the cell it holds).
//   Trace (PROBE_TRACE): the probes updated this frame (a cascade's probes whose index modulo its period is this frame's
//       phase), `rays` rays each (a spherical Fibonacci set turned by the frame's rotation), into the environment alone
//       (kStatic: what moves would make probes flicker). At a front face: its albedo x (the sun through a shadow ray +
//       the game's lamps, each through one (lamps.hlsli) + the probes' own irradiance there: every bounce, over
//       updates) / pi; at an opaque back face its distance alone,
//       negative (the probe is in geometry); a masked surface's back is a front (two-sided foliage); a miss: the sky
//       (gi.hlsl's Level). Then kFixedRays rays of a set that never turns, their signed distance alone: the probe's
//       state's (RTXGI's fixed rays; session 38: decided from the turned rays, a probe at the market switched itself off
//       and on from update to update, and the light round it pulsed). Into Rays: float4 (radiance, signed distance) a
//       ray, rays + kFixedRays a probe.
//   Blend (PROBE_BLEND): a thread group an updated probe. Its 6 x 6 irradiance texels: the rays' radiance weighted by
//       the cosine to the texel's direction (the cosine-weighted mean radiance: irradiance over pi), its 14 x 14
//       distance texels: the distance and its square (in spacings, at most kDistanceCap) weighted by the cosine to the
//       50th power; each blended with the probe's previous by the hysteresis (none for a probe taking a new cell, the
//       running mean's n / (n + 1) over its first updates up to it, a sudden jump damped; no less for a big change:
//       an interior's noisy updates set that off most of the time and the light followed the noise, the probes' build
//       6), then the borders copied (octahedral: an edge mirrored about its middle, a corner from the opposite one) so
//       a bilinear lookup never wraps; the turned rays alone (fixed
//       directions blended in every update would print their pattern into the maps). Its state, from the fixed rays
//       alone, so a still scene answers it the same way every update: classification (off while more than a quarter of
//       them meet back faces: in geometry, or while one meets a front face nearer than too_near cm: on a surface or in
//       a gap) and, during its first kRelocateUpdates updates in its cell, relocation
//       (Majercik 2021: out through the nearest back face when inside; off a front face nearer than kMinFrontFace
//       spacings, toward the farthest front face; back toward its cell's point when nothing is near; a move kept only
//       within kMaxOffset spacings); then it stays put.
//   Sample (PROBE_SAMPLE): per pixel of the view rect, its surface's irradiance over pi from the probes: the finest
//       cascade that holds the point (fading to the next over its last two cells, measured from the camera's own point
//       so the fade moves smoothly as the lattice scrolls by whole cells); the 8 probes round it weighted by their
//       trilinear position, their facing ((1 + cos)^2 / 4 + 0.2), their Chebyshev visibility from the point lifted off
//       its surface (normal_lift along the normal, view_lift toward the camera, in spacings), small weights crushed,
//       those behind its flat surface only where those in front cannot light it (CascadeIrradiance); their
//       irradiance blended as its square root. B = PreExposure x it, the marker in alpha (composite_patch's
//       kProbes takes it for the game's probe light); where no cascade holds the point or no probe there is lit, B
//       stays as SampleGI wrote it (the game's light). ACCUMULATE=1, the tests' form: added into Out (float4, .w 1).
//   Gather (PROBE_GATHER, tests only): the light gathered at the reference's pixels by rays of their own, the probes
//       taking every later bounce (the screen probes' brief, step 1).
// All three do nothing in a frame whose view our scene does not fit (scene_fit.hlsl's verdict, u8) or before the sky's
// first update (ProbesWork).
// SPDX-License-Identifier: MIT

#include "view_layout.h"
#include "sky_level.hlsli"

Texture2D<float> Depth : register(t0);       // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);   // world normal * 0.5 + 0.5 (hair: its tangent)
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
#if ACCUMULATE
RWByteAddressBuffer Out : register(u1);      // float4 a pixel of the view rect, out_pitch pixels a row
#elif PROBE_SAMPLE
RWTexture2D<float4> EnvironmentIrradianceB : register(u0);
#endif
RWByteAddressBuffer Rays : register(u4);        // the updated probes' rays: float4 (radiance, signed distance)
RWByteAddressBuffer Irradiance : register(u5);  // a probe's 8 x 8 texels, half4 each
RWByteAddressBuffer Distance : register(u6);    // a probe's 16 x 16 texels, half2 each (in spacings)
RWByteAddressBuffer State : register(u7);       // a probe's ProbeState, 32 bytes
RWByteAddressBuffer Fit : register(u8);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {  // src/gi.cpp, LightInputs
#include "light_constants.hlsli"
};

// A cascade (src/probes.cpp, ProbeConstants).
struct Cascade {
  int3 origin;        // its lattice's first cell, world (cells of `spacing`)
  float spacing;      // cm
  uint first_probe;   // its probes' first index in the buffers
  uint update_first;  // its first entry in this frame's updates
  uint update_count;  // its probes updated this frame
  uint period;        // a probe updates on the frames its index modulo `period` is `phase`
  uint phase;
  int z_shift;        // probes build 9: its lattice stands this many cells higher than centred on the camera's cell
  uint2 padding;
};
cbuffer ProbeConstants : register(b2) {
  Cascade cascades[3];
  float4 rotation[3];         // the frame's turn of the rays (rows)
  float hysteresis;           // a texel's share of its previous value
  uint rays;                  // a probe's rays an update
  uint updated;               // probes updated this frame, every cascade
  uint probe_flags;           // kOneBounce, for the tests
  float probe_max_distance;   // cm: a probe ray's end
  float3 centre;              // world, cm: the point the cascades are placed round (the camera's), their fades'
  float normal_lift;          // spacings: a point's lift off its surface for its probes' visibility, along its normal
  float view_lift;            // and toward the camera (or a ray's start)
  uint lamp_count;            // lamps.hlsli's: the lamps in LampsIn
  uint responsive;            // probes build 7: the light given changed lately: every texel takes the base hysteresis
  float too_near;             // probes build 8, cm: a probe still this near a front face is off
  float behind_margin;        // probes build 8, spacings: behind a point's flat surface past this (the pixels' sampling)
};

#include "alpha.hlsli"
#include "albedo.hlsli"
#include "scene_rays.hlsli"
#include "surface_rays.hlsli"
#include "gi_light.hlsli"
#include "lamps.hlsli"

static const int3 kDims = int3(32, 32, 16);
static const uint kCascades = 3;
static const uint kIrradianceSide = 8, kIrradianceInside = 6;  // texels: with a texel of border, inside it
static const uint kDistanceSide = 16, kDistanceInside = 14;
static const uint kIrradianceBytes = kIrradianceSide * kIrradianceSide * 8;
// Every probe's irradiance map (probes.hpp's kProbes of them), then each probe's texels' moments.
static const uint kTexelMoments = kCascades * uint(kDims.x * kDims.y * kDims.z) * kIrradianceBytes;
static const uint kMomentsBytes = 6 * 6 * 16;
static const uint kDistanceBytes = kDistanceSide * kDistanceSide * 4;
static const uint kStateBytes = 32;
static const uint kStatic = 0x02;           // InstanceMask bit of the environment alone (draws.hpp)
static const uint kActive = 1, kLit = 2;    // a probe's flags: not in geometry; blended since it took its cell
// Lamps build 4: set by Trace when this update's rays meet the reach of a lamp the kept list marks (its coming, going
// or a change of its colour is recent); Blend then takes the update as a change of light (the base hysteresis), and
// the state it writes comes back without it.
static const uint kLampMarked = 4;
static const uint kOneBounce = 1;           // probe_flags: the probes' own light left out at their hits (a test)
// Probes build 7 (docs/plan.md): each irradiance texel's hysteresis from its own updates (probe_flags kAdaptive).
// Per interior texel two running means of d, an update's relative difference from the texel before it: v, of d^2 by
// 0.9 (the updates' spread), and m, of d by 0.8 (a change that lasts shows in it within a few updates, the noise
// averaged down to a third). The texel's hysteresis from them as they were before this update (so an update's own
// value never sets its weight: no bias): a change of light while |m| is beyond 3 times its own noise (sqrt(0.11 v), v
// at least kSpreadFloor; rare bright rays make v large, so a real change seldom shows in a noisy texel: the add-on
// says when the light given changed, `responsive`), the base hysteresis then and v left as it was; else 1 - 2 t^2 / v
// within [hysteresis,
// kMaxHysteresis], t = kNoiseTarget. During a probe's first kLearnUpdates updates both always learn and the running
// mean's share rules. Kept after every probe's irradiance map in the same buffer (kTexelMoments, 16 bytes a texel):
// the texel at full precision (a half float cannot take the small steps a slow average makes: they rounded away and a
// texel stalled short of a change), then v and m as halves; the half map is written from it for the pixels to read.
// No jump damping with it (the long average takes a rare bright ray).
static const uint kAdaptive = 16;
static const float kNoiseTarget = 0.008, kMaxHysteresis = 0.999, kSpreadFloor = 0.0025;
static const uint kLearnUpdates = 33;
static const float kDistanceCap = 4;        // spacings: farther is all the same to a probe's 8 neighbours' points
static const float kMinFrontFace = 0.2;     // spacings: a probe nearer a surface than this moves off it
static const float kMaxOffset = 0.45;       // spacings: a probe's furthest move from its cell
static const uint kMaxRays = 256;
static const uint kFixedRays = 32;          // a probe's rays that never turn, its state's (probes.hpp)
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

// Directions on the octahedron's square, [-1, 1]^2.
float2 OctFromDirection(float3 d) {
  d /= abs(d.x) + abs(d.y) + abs(d.z);
  float2 e = d.xy;
  if (d.z < 0) e = (1 - abs(d.yx)) * float2(d.x >= 0 ? 1 : -1, d.y >= 0 ? 1 : -1);
  return e;
}

float3 DirectionFromOct(float2 e) {
  float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
  const float t = saturate(-n.z);
  n.x += n.x >= 0 ? -t : t;
  n.y += n.y >= 0 ? -t : t;
  return normalize(n);
}

// The direction of a texel inside a map of `inside` texels a side (x, y from 0).
float3 TexelDirection(uint2 texel, uint inside) { return DirectionFromOct((float2(texel) + 0.5) / inside * 2 - 1); }

float3 IrradianceTexel(uint p, uint2 t) {
  const uint2 v = Irradiance.Load2(p * kIrradianceBytes + (t.y * kIrradianceSide + t.x) * 8);
  return float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
}

float2 DistanceTexel(uint p, uint2 t) {
  const uint v = Distance.Load(p * kDistanceBytes + (t.y * kDistanceSide + t.x) * 4);
  return float2(f16tof32(v), f16tof32(v >> 16));
}

// Bilinear lookups in a probe's bordered maps (the border keeps the four texels inside the map).
float3 SampleIrradiance(uint p, float3 d) {
  const float2 x = (OctFromDirection(d) * 0.5 + 0.5) * kIrradianceInside + 0.5;  // texel centres at .5; border at 0
  const uint2 a = uint2(clamp(floor(x), 0, kIrradianceSide - 2));
  const float2 f = saturate(x - a);
  return lerp(lerp(IrradianceTexel(p, a), IrradianceTexel(p, a + uint2(1, 0)), f.x),
              lerp(IrradianceTexel(p, a + uint2(0, 1)), IrradianceTexel(p, a + uint2(1, 1)), f.x), f.y);
}

float2 SampleDistance(uint p, float3 d) {
  const float2 x = (OctFromDirection(d) * 0.5 + 0.5) * kDistanceInside + 0.5;
  const uint2 a = uint2(clamp(floor(x), 0, kDistanceSide - 2));
  const float2 f = saturate(x - a);
  return lerp(lerp(DistanceTexel(p, a), DistanceTexel(p, a + uint2(1, 0)), f.x),
              lerp(DistanceTexel(p, a + uint2(0, 1)), DistanceTexel(p, a + uint2(1, 1)), f.x), f.y);
}

// The probes of cascade `ci` round the world point `world` (its surface's normal `n`, `v` toward the camera or the
// ray's start): their weighted square-root irradiance and their weights. In the pixels' sampling (PROBE_SAMPLE) in two
// sums: the probes on the side of the surface its flat normal `plane` faces (their offset from the point along it above
// -kBehindMargin spacings) and those behind it; elsewhere all in the first.
struct CascadeSums {
  float3 front;
  float front_weights;
  float3 behind;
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
static const uint kAllProbes = 2, kShowBehind = 4, kShowOff = 8;

CascadeSums CascadeIrradiance(uint ci, float3 world, float3 n, float3 v, float3 plane) {
  const Cascade c = cascades[ci];
  const float3 p = world + (n * normal_lift + v * view_lift) * c.spacing;  // lifted off its surface
  const float3 lattice = p / c.spacing - float3(c.origin);
  const int3 base = int3(floor(lattice));
  const float3 alpha = saturate(lattice - float3(base));
  float3 sum = 0, sum_behind = 0;
  float weights = 0, weights_behind = 0, off = 0;
  [unroll] for (uint i = 0; i < 8; ++i) {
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
    const float3 to_probe = normalize(probe - world);
    const float wrap = (dot(to_probe, n) + 1) * 0.5;
    float weight = wrap * wrap + 0.2;
    // Chebyshev: the probe's mean distance (and its square) toward the lifted point against the point's.
    const float3 out_of_probe = p - probe;
    const float distance = length(out_of_probe);
    const float2 moments = SampleDistance(index, out_of_probe / max(distance, 1e-4));
    const float d = distance / c.spacing;
    if (d > moments.x) {
      const float variance = abs(moments.x * moments.x - moments.y), past = d - moments.x;
      const float chebyshev = variance / (variance + past * past);
      weight *= max(0.05, chebyshev * chebyshev * chebyshev);
    }
    weight = max(1e-6, weight);
    if (weight < 0.2) weight *= weight * weight / (0.2 * 0.2);  // crushed
    const float3 trilinear = lerp(1 - alpha, alpha, float3(corner));
    weight *= trilinear.x * trilinear.y * trilinear.z;
    const float3 root = sqrt(max(SampleIrradiance(index, n), 0));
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

bool ProbesIrradiance(float3 world, float3 n, float3 v, float3 plane, out float3 irradiance) {
  irradiance = 0;
  float taken = 0;
  [unroll] for (uint ci = 0; ci < kCascades; ++ci) {
    if (taken >= 1) break;
    const Cascade c = cascades[ci];
    const float3 offset = world - centre;
    float3 reach = float3(kDims / 2 - 2) - abs(offset) / c.spacing;
    reach.z += offset.z >= 0 ? c.z_shift : -c.z_shift;
    const float edge = min(min(reach.x, reach.y), reach.z);
    if (edge < 0.5) continue;
    const CascadeSums r = CascadeIrradiance(ci, world, n, v, plane);
#if PROBE_SAMPLE
    const float all = r.front_weights + r.behind_weights;
    const float keep = (probe_flags & kAllProbes) != 0 || !(all > 0)
                           ? 1
                           : 1 - saturate(r.front_weights / (kFrontShare * all));
    const float weights = r.front_weights + keep * r.behind_weights;
    if (!(weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float3 root = (r.front + keep * r.behind) / weights;
    irradiance += share * ((probe_flags & kShowOff) != 0      ? kShowLevel * r.off
                           : (probe_flags & kShowBehind) != 0 ? kShowLevel * r.behind_weights / all
                                                              : root * root);
#else  // the probes' own rays' hits: every probe in one sum (the behind sums stay 0), DDGI's
    if (!(r.front_weights > 0)) continue;
    const float share = saturate((edge - 0.5) * 0.5) * (1 - taken);
    const float3 root = r.front / r.front_weights;
    irradiance += share * root * root;
#endif
    taken += share;
  }
  if (!(taken > 0)) return false;
  irradiance /= taken;
  return true;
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

// Whether the probes work this frame (the same for every thread): our scene fits the view (scene_fit.hlsl; session
// 38's pause menu: our scene, the ship, stood in front of the menu's stage), and the sky has had its first update (until
// then gi.hlsl's Level holds first_sky, a default several times the fitted sky: session 38's first press lit the probes
// with it). Otherwise they keep what they learnt, and every pixel keeps the game's light.
bool ProbesWork() {
  if (Fit.Load(0) != 0) return false;
  return sky_on == 0 || SkyLevelIn.Load(12) != 0;  // Level's update count after the sky's colour
}

// The k-th probe updated this frame: its cascade, its index within it and in the buffers, the cell it now holds.
void UpdatedProbe(uint k, out uint ci, out uint p, out int3 cell) {
  ci = 0;
  [unroll] for (uint c = 1; c < kCascades; ++c)
    if (k >= cascades[c].update_first) ci = c;
  const Cascade c = cascades[ci];
  const uint i = (k - c.update_first) * c.period + c.phase;
  p = c.first_probe + i;
  cell = CellOf(c, SlotOf(i));
}

#if PROBE_TRACE

// A row of thread groups an updated probe (k), its rays along the row (a dispatch's groups are at most 65,535 each way:
// every probe in a frame, the tests' convergence, would be 98,304 groups in one row): its turned rays, then its fixed
// ones (their signed distance alone).
[numthreads(64, 1, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint k = id.y, r = id.x;
  if (k >= updated || r >= RayStride() || !ProbesWork()) return;
  const bool fixed = r >= rays;
  uint ci, p;
  int3 cell;
  UpdatedProbe(k, ci, p, cell);
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world = world + this
  RayDesc ray;
  ray.Origin = float3(cell) * c.spacing + (fresh ? 0 : s.offset) + pre;
  ray.Direction = fixed ? FixedRayDirection(r - rays) : ProbeRayDirection(r);
  ray.TMin = 0;
  ray.TMax = probe_max_distance;
  // The environment alone; a masked surface's hit remembered (its back is a front: two-sided foliage).
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic, ray);
  float masked_t = -1;
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  float3 radiance = 0;
  float distance = probe_max_distance;
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    const bool masked = t == masked_t;
    if (!query.CommittedTriangleFrontFace() && !masked) {
      distance = -t;  // inside geometry
    } else if (fixed) {
      distance = t;   // the state's ray: no light
    } else {
      distance = t;
      const float3 hit = ray.Origin + ray.Direction * t;
      const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
      float3 normal, albedo;
      const float bias = normal_bias + normal_scale * length(hit - camera);
      const float3 sun = HitSunOverPi(query, ray.Direction, hit, bias, kStatic, normal, albedo);
      bool marked = false;
      const float3 lamps = LampsOverPi(hit, normal, bias, kStatic, pre, marked);
      if (marked) State.InterlockedOr(p * kStateBytes + 12, kLampMarked);  // ProbeState's flags (lamps build 4)
      float3 bounced = 0;
      if ((probe_flags & kOneBounce) == 0) ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced);
      radiance = albedo * (sun + lamps + bounced);
    }
  } else if (sky_on != 0 && !fixed) {
    radiance = SkyShare(ray.Direction) * asfloat(SkyLevelIn.Load3(0));
  }
  if (!all(isfinite(radiance))) radiance = 0;  // a degenerate hit: one NaN blended in would stay in the probe
  Rays.Store4((k * RayStride() + r) * 16, asuint(float4(radiance, distance)));
}

#elif PROBE_BLEND

groupshared float4 g_rays[kMaxRays];        // the probe's turned rays: radiance, signed distance
groupshared float3 g_directions[kMaxRays];  // and their directions
groupshared float g_fixed[kFixedRays];      // its fixed rays' signed distances (the state's)
groupshared float3 g_irradiance[kIrradianceInside * kIrradianceInside];
groupshared float2 g_distance[kDistanceInside * kDistanceInside];

static const uint kDistanceTexels = kDistanceInside * kDistanceInside;        // threads 0-195
static const uint kIrradianceTexels = kIrradianceInside * kIrradianceInside;  // threads 196-231
static const uint kIrradianceBorderFirst = 64;  // the distance map's 60 border texels on threads 0-59, these after
static const uint kStateThread = 255;

// A border texel's source inside the map of `side` texels (octahedral: an edge mirrored about its middle, a corner from
// the opposite corner).
uint2 BorderSource(uint2 b, uint side) {
  const uint last = side - 1;
  if (b.x == 0 && b.y == 0) return uint2(side - 2, side - 2);
  if (b.x == last && b.y == 0) return uint2(1, side - 2);
  if (b.x == 0 && b.y == last) return uint2(side - 2, 1);
  if (b.x == last && b.y == last) return uint2(1, 1);
  if (b.y == 0) return uint2(last - b.x, 1);
  if (b.y == last) return uint2(last - b.x, side - 2);
  if (b.x == 0) return uint2(1, last - b.y);
  return uint2(side - 2, last - b.y);
}

// The b-th of a map's 4 (side - 1) border texels: the top row, the bottom row, then the left and right columns.
uint2 BorderTexel(uint b, uint side) {
  if (b < side) return uint2(b, 0);
  if (b < 2 * side) return uint2(b - side, side - 1);
  const uint i = b - 2 * side;
  return i < side - 2 ? uint2(0, i + 1) : uint2(side - 1, i - (side - 2) + 1);
}

// A thread group an updated probe, a thread a texel: each thread one pass over the probe's rays, which wait in group
// memory with their directions.
[numthreads(256, 1, 1)] void Blend(uint3 group : SV_GroupID, uint flat : SV_GroupIndex) {
  if (!ProbesWork()) return;  // the whole group alike
  const uint k = group.x;
  uint ci, p;
  int3 cell;
  UpdatedProbe(k, ci, p, cell);
  const Cascade c = cascades[ci];
  const ProbeState s = LoadState(p);
  const bool fresh = any(s.cell != cell) || (s.flags & kLit) == 0;
  for (uint r = flat; r < rays; r += 256) {
    g_rays[r] = asfloat(Rays.Load4((k * RayStride() + r) * 16));
    g_directions[r] = ProbeRayDirection(r);
  }
  if (flat < kFixedRays) g_fixed[flat] = asfloat(Rays.Load((k * RayStride() + rays + flat) * 16 + 12));
  GroupMemoryBarrierWithGroupSync();
  // The running mean's share, n / (n + 1) after n updates in its cell, up to the hysteresis (the first update whole):
  // each update carries one more bounce, which the 0.97 alone took about 33 updates to let in (session 40: the light
  // "took a second to stabilize").
  const float h = fresh ? 0 : min(hysteresis, float(s.updates) / float(s.updates + 1));
  if (flat < kDistanceTexels) {
    // Distance: the mean distance and its square in spacings, weighted by the cosine to the 50th power.
    const uint2 t = uint2(flat % kDistanceInside, flat / kDistanceInside);
    const float3 d = TexelDirection(t, kDistanceInside);
    float2 sum = 0;
    float weights = 0;
    for (uint r = 0; r < rays; ++r) {
      const float cosine = dot(d, g_directions[r]);
      if (cosine <= 0) continue;
      const float w = pow(cosine, 50);
      const float x = min(abs(g_rays[r].w) / c.spacing, kDistanceCap);
      sum += w * float2(x, x * x);
      weights += w;
    }
    const uint2 texel = t + 1;
    float2 result = weights > 0 ? sum / weights : float2(kDistanceCap, kDistanceCap * kDistanceCap);
    if (!fresh) result = lerp(result, DistanceTexel(p, texel), h);
    g_distance[flat] = result;
    Distance.Store(p * kDistanceBytes + (texel.y * kDistanceSide + texel.x) * 4,
                   f32tof16(result.x) | (f32tof16(result.y) << 16));
  } else if (flat < kDistanceTexels + kIrradianceTexels) {
    // Irradiance: the cosine-weighted mean radiance of the rays that met no back face.
    const uint i = flat - kDistanceTexels;
    const uint2 t = uint2(i % kIrradianceInside, i / kIrradianceInside);
    const float3 d = TexelDirection(t, kIrradianceInside);
    float3 sum = 0;
    float weights = 0;
    for (uint r = 0; r < rays; ++r) {
      const float4 ray = g_rays[r];
      const float w = dot(d, g_directions[r]);
      if (ray.w < 0 || w <= 0) continue;
      sum += w * ray.rgb;
      weights += w;
    }
    const uint2 texel = t + 1;
    float3 result = weights > 0 ? sum / weights : 0;
    const bool adaptive = (probe_flags & kAdaptive) != 0;
    const uint at = kTexelMoments + p * kMomentsBytes + i * 16;  // with kAdaptive: the texel, v and m
    if (!fresh) {
      const float3 old = adaptive ? asfloat(Irradiance.Load3(at)) : IrradianceTexel(p, texel), delta = result - old;
      const float scale = max(Luminance(old), 1e-3);
      if (!adaptive && Luminance(delta) > 4 * scale) result = old + delta * 0.25;  // a sudden jump damped
      float texel_h = h;
      if (adaptive) {
        // Probes build 7: slower where this texel's updates scatter (lamps at night, an interior's few rays to its
        // windows), the base where they agree or the light changes.
        const uint word = Irradiance.Load(at + 12);
        const float v = f16tof32(word), m = f16tof32(word >> 16);
        const float d = (Luminance(result) - Luminance(old)) / scale;
        const bool learning = s.updates < kLearnUpdates;
        const bool change = responsive != 0 || (s.flags & kLampMarked) != 0 ||
                            (!learning && abs(m) > 3 * sqrt(0.11 * max(v, kSpreadFloor)));
        if (!learning && !change)
          texel_h = min(clamp(1 - 2 * kNoiseTarget * kNoiseTarget / max(v, 1e-8), hysteresis, kMaxHysteresis),
                        float(s.updates) / float(s.updates + 1));
        const float v_next = change ? v : lerp(d * d, v, 0.9), m_next = lerp(d, m, 0.8);
        Irradiance.Store(at + 12,
                         f32tof16(min(v_next, 60000.0)) | (f32tof16(clamp(m_next, -60000.0, 60000.0)) << 16));
      }
      // The hysteresis as it is, whatever the change: lowered for a change of more than a quarter (DDGI's way to follow
      // a change of light at once), an interior's updates, whose few rays to its windows make each a quarter off,
      // lowered it most of the time and the light drifted in slow waves (session 41; build 6: the drift in Kalm's
      // covered places 2.4% -> 0.6%). A real change now comes in at the hysteresis's pace.
      result = lerp(result, old, texel_h);
    } else if (adaptive) {
      Irradiance.Store(at + 12, 0);  // a fresh texel's moments start afresh
    }
    result = min(result, kMaxIrradiance);
    if (adaptive) Irradiance.Store3(at, asuint(result));
    g_irradiance[i] = result;
    Irradiance.Store2(p * kIrradianceBytes + (texel.y * kIrradianceSide + texel.x) * 8,
                      uint2(f32tof16(result.r) | (f32tof16(result.g) << 16), f32tof16(result.b)));
  }
  GroupMemoryBarrierWithGroupSync();
  // The borders, from the interior just written (group memory): a thread a border texel.
  if (flat < 4 * (kDistanceSide - 1)) {
    const uint2 b = BorderTexel(flat, kDistanceSide);
    const uint2 from = BorderSource(b, kDistanceSide) - 1;
    const float2 v = g_distance[from.y * kDistanceInside + from.x];
    Distance.Store(p * kDistanceBytes + (b.y * kDistanceSide + b.x) * 4, f32tof16(v.x) | (f32tof16(v.y) << 16));
  } else if (flat >= kIrradianceBorderFirst && flat < kIrradianceBorderFirst + 4 * (kIrradianceSide - 1)) {
    const uint2 b = BorderTexel(flat - kIrradianceBorderFirst, kIrradianceSide);
    const uint2 from = BorderSource(b, kIrradianceSide) - 1;
    const float3 v = g_irradiance[from.y * kIrradianceInside + from.x];
    Irradiance.Store2(p * kIrradianceBytes + (b.y * kIrradianceSide + b.x) * 8,
                      uint2(f32tof16(v.r) | (f32tof16(v.g) << 16), f32tof16(v.b)));
  }
  // Its state, from its fixed rays alone (RTXGI's; Majercik 2021's rules), by a thread the texels leave idle: a still
  // scene answers it the same way every update.
  if (flat == kStateThread) {
    uint back_faces = 0;
    float nearest_back = 1e30, nearest_front = 1e30, farthest_front = 0;
    float3 back_direction = 0, front_direction = 0, far_direction = 0;
    for (uint f = 0; f < kFixedRays; ++f) {
      const float w = g_fixed[f];
      const float3 d = FixedRayDirection(f);
      if (w < 0) {
        ++back_faces;
        if (-w < nearest_back) {
          nearest_back = -w;
          back_direction = d;
        }
        continue;
      }
      const float t = min(w, probe_max_distance);  // a miss: as far as a ray goes
      if (t < nearest_front) {
        nearest_front = t;
        front_direction = d;
      }
      if (t > farthest_front) {
        farthest_front = t;
        far_direction = d;
      }
    }
    ProbeState n = s;
    if (fresh) {
      n.offset = 0;
      n.updates = 0;
    }
    const bool inside = back_faces * 4 > kFixedRays;
    if (n.updates < kRelocateUpdates) {
      const float min_front = kMinFrontFace * c.spacing;
      float3 offset = n.offset;
      if (inside) {
        if (nearest_back < 1e30) offset += back_direction * (nearest_back + 0.5 * min_front);  // out through it
      } else if (nearest_front < min_front) {
        // Off a surface too near: toward the farthest front face, and only when that is away from the nearest (a move
        // toward the nearest would go through it).
        if (dot(front_direction, far_direction) <= 0) offset += far_direction * min(farthest_front, min_front);
      } else {
        const float back = min(nearest_front - min_front, length(offset));  // back toward its cell's point
        if (back > 0) offset -= normalize(offset) * back;
      }
      if (all(abs(offset) <= kMaxOffset * c.spacing)) n.offset = offset;  // a move kept only within kMaxOffset
    }
    // Off while in geometry or too near a front face (probes build 8), judged from where this update's fixed rays
    // started: a probe that relocation moves clear is on from its next update; one that cannot leave stays off.
    const bool near_surface = nearest_front < too_near;
    n.flags = kLit | (inside || near_surface ? 0 : kActive);
    n.cell = cell;
    n.updates = n.updates + 1;
    StoreState(p, n);
  }
}

#elif PROBE_SAMPLE

[numthreads(8, 8, 1)] void Sample(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y || !ProbesWork()) return;  // the game's light stays
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;  // the sky
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) return;  // SampleGI's not valid here: left as it is
#endif
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 toward_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  float3 irradiance;
  if (!ProbesIrradiance(s.surface - pre, s.normal, toward_camera, s.geometric, irradiance))
    return;  // the game's light here
#if ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(irradiance * pre_exposure, 2);
#endif
}

#elif PROBE_GATHER

// Tests only (tests/probes_test.cpp --gather; docs/plan.md, stage 5, "Screen probes", step 1): the light gathered at
// the pixels with the probes for every later bounce, as screen probes would take it. At every `samples_pitch`-th pixel
// of the view rect each way (the reference's pixels: tests/gi_reference.hlsl, Paths), rays_and_frame's low 16 bits of
// rays from the pixel's surface as the reference's first ray (uniform over the shading normal's hemisphere, mirrored
// above the geometric surface, weight 2 cos), into the environment alone; at a front face what a probe's ray takes there
// (Trace: its albedo x (the sun through a shadow ray + the lamps + the probes' irradiance)), at an opaque back face
// nothing, at a miss the sky. Sums into Out (float4 a reference pixel, out_pitch a row: .w counts the rays). The
// probes' constants as the last update's. GATHER_HITS=2: one more bounce traced (cosine-weighted off the first hit, its
// albedo the weight, as the reference's paths) before the probes take the rest.
#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
[numthreads(8, 8, 1)] void Gather(uint3 id : SV_DispatchThreadID) {
  const uint step = samples_pitch;
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 offset = id.xy * step + step / 2;
  if (offset.x >= rect_size.x || offset.y >= rect_size.y || !ProbesWork()) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const uint samples = rays_and_frame & 0xFFFFu, dispatch = rays_and_frame >> 16;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(dispatch * 0xCB1AB31Fu ^ 0x51E7u)));
  float3 sum = 0;
  for (uint i = 0; i < samples; ++i) {
    const float z = Random(state), phi = 2 * kPi * Random(state);
    const float r = sqrt(max(0.0, 1 - z * z));
    float3 direction = normalize(r * cos(phi) * s.tangent + r * sin(phi) * s.bitangent + z * s.normal);
    const float below = dot(direction, s.geometric);
    if (below < 0) direction -= 2 * below * s.geometric;
    float3 weight = 2 * z, origin = s.origin, radiance = 0;
    float start = s.bias;
    for (uint hits = 0; hits < GATHER_HITS; ++hits) {
      RayDesc ray;
      ray.Origin = origin;
      ray.Direction = direction;
      ray.TMin = start;
      ray.TMax = max_distance;
      RayQuery<RAY_FLAG_NONE> query;
      query.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic, ray);
      float masked_t = -1;
      while (query.Proceed()) {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                             query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics())) {
          masked_t = query.CandidateTriangleRayT();
          query.CommitNonOpaqueTriangleHit();
        }
      }
      if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        if (sky_on != 0) radiance += weight * SkyShare(direction) * sky;
        break;
      }
      const float t = query.CommittedRayT();
      if (!query.CommittedTriangleFrontFace() && t != masked_t) break;  // inside geometry: no light
      const float3 hit = ray.Origin + ray.Direction * t;
      const float bias = normal_bias + normal_scale * length(hit - camera);
      float3 normal, albedo;
      const float3 sun = HitSunOverPi(query, ray.Direction, hit, bias, kStatic, normal, albedo);
      bool marked = false;
      const float3 lamps = LampsOverPi(hit, normal, bias, kStatic, pre, marked);
      radiance += weight * albedo * (sun + lamps);
      weight *= albedo;
      if (hits + 1 == GATHER_HITS) {  // the probes take every bounce after the last traced one
        float3 bounced = 0;
        if ((probe_flags & kOneBounce) == 0) ProbesIrradiance(hit - pre, normal, -ray.Direction, normal, bounced);
        radiance += weight * bounced;
        break;
      }
      const float u = Random(state), v = 2 * kPi * Random(state);  // on, cosine-weighted off the hit's normal
      float3 tb, bb;
      Basis(normal, tb, bb);
      direction = normalize(sqrt(u) * cos(v) * tb + sqrt(u) * sin(v) * bb + sqrt(max(0.0, 1 - u)) * normal);
      origin = hit + normal * bias;
      start = 0;
    }
    if (all(isfinite(radiance))) sum += radiance;
  }
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(sum, samples)));
}

#endif
