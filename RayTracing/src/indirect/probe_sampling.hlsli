// Included by indirect/probes_common.hlsli after the shared bindings.
// SPDX-License-Identifier: MIT

#include "lighting/shown_light.hlsli"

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

// Only on the right scene, and once the sky's first word is written (gi.hlsl, Level).
bool ProbesWork() { return Fit.Load(0) == 0 && (sky_on == 0 || SkyLevelIn.Load(12) != 0); }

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
