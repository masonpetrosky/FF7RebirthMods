// Stage 5's lamps (docs/plan.md, stage 5, "Lamps"; src/lamps.hpp): the game's local lights at a ray's hit, shared by
// the probes (probes.hlsl, Trace) and the tests' reference of every bounce (tests/gi_reference.hlsl, Paths). Each lamp
// as the game's radial light pixel shader lights a pixel (docs/recon.md, "The game's lights", decompiled): with d the
// distance to the light (cm), window = saturate(1 - (d^2 / r^2)^2)^2 and nothing inside the source sphere; a spot's
// saturate((dot(L, Direction) - cos outer) x scale)^2; N.L wrapped over the source sphere's horizon (Unreal's
// SphereHorizonCosWrap); irradiance = Color x window x spot x N.L / max(1, d^2). Seen through one shadow ray from the
// hit toward the light, stopped kLampClearance short of its source sphere (a bulb inside a fitting of the environment's
// geometry would otherwise light nothing: the game draws these lights unshadowed). A hit tests only the lamps its cell
// of the lamps' world grid lists (lamps::BuildGrid, after the lamps in LampsIn; docs/plan.md, stage 6, "Every lamp,
// through a grid"), in the lamps' order, so its sum is the sum over every lamp; a grid of no cells: every lamp tested.
// Include after scene_rays.hlsli; the includer declares, before including:
//   ByteAddressBuffer LampsIn;  // lamps::Lamp records, 64 bytes each, then their grid
//   uint lamp_count;            // how many
// SPDX-License-Identifier: MIT

static const float kLampClearance = 25;  // cm
#if GATHER_TAG
// Tests only (probes_test --pixel-tag): the brightest lamp of the last LampsOverPi, its share's luminance and distance.
static float g_tag_lamp_best = 0, g_tag_lamp_d = 0;
#endif

// The lamps' irradiance at `hit` (translated world) with normal `n`, over pi: `pre` the View's PreViewTranslation
// (translated = world + pre), the shadow rays started `bias` (cm) off the hit, against the instances `mask` selects.
// `marked` set when the hit is within the reach of a lamp the kept list marks, whatever the surface's facing (lamps
// build 4: its coming, going or a change of its colour is recent); a lamp with no colour (one gone) lights nothing.
float3 LampsOverPi(float3 hit, float3 n, float bias, uint mask, float3 pre, inout bool marked) {
  float3 sum = 0;
#if GATHER_TAG
  g_tag_lamp_best = 0;
  g_tag_lamp_d = 0;
#endif
  if (lamp_count == 0) return 0;
  // The hit's cell: its first entry and count (no grid: every lamp, in order).
  const uint grid = lamp_count * 64;
  const float4 origin = asfloat(LampsIn.Load4(grid));  // origin (world), 1 / the cell's size
  const uint4 dims = LampsIn.Load4(grid + 16);          // cells along x, y, z; the entries' start
  uint first = 0, count = lamp_count, entries = 0;
  if (dims.x != 0) {
    const int3 cell = int3(floor((hit - pre - origin.xyz) * origin.w));
    if (any(cell < 0) || any(cell >= int3(dims.xyz))) return 0;  // past every lamp's sphere
    const uint2 list = LampsIn.Load2(grid + 32 + ((uint(cell.z) * dims.y + uint(cell.y)) * dims.x + uint(cell.x)) * 8);
    first = list.x;
    count = list.y & 0xFFFF;  // every lamp of the cell, the gone ones' marks too
    entries = grid + dims.w;
  }
  for (uint k = 0; k < count; ++k) {
    const uint i = dims.x != 0 ? LampsIn.Load(entries + (first + k) * 4) : k;
    const uint at = i * 64;
    const float4 a = asfloat(LampsIn.Load4(at));  // position (world), inverse radius
    const float3 to = a.xyz + pre - hit;
    const float d2 = dot(to, to);
    const float x = d2 * a.w * a.w;
    if (!(x < 1)) continue;  // outside its radius: the rest of its record not read (lamps build 4)
    float window = saturate(1 - x * x);
    window *= window;
    const float4 b = asfloat(LampsIn.Load4(at + 16));  // colour, source radius
    if (!(window > 0) || d2 < b.w * b.w || !(d2 > 1e-4)) continue;
    const float4 c = asfloat(LampsIn.Load4(at + 32));  // direction (a spot's, toward the light), the outer cosine
    const float3 l = to * rsqrt(d2);
    float spot = 1;
    if (c.w > -2) {
      spot = saturate((dot(l, c.xyz) - c.w) * asfloat(LampsIn.Load(at + 48)));
      spot *= spot;
      if (!(spot > 0)) continue;
    }
    if (LampsIn.Load(at + 52) != 0) marked = true;
    if (!any(b.xyz > 0)) continue;  // gone: its mark alone
    float nol = dot(n, l);
    if (b.w > 0) {  // the source sphere's horizon
      const float sin_a = sqrt(saturate(b.w * b.w / max(1.0, d2)));
      if (sin_a > max(1e-5, nol)) {
        const float wrap = max(-sin_a, nol) + sin_a;
        nol = wrap * wrap * 0.25 / sin_a;
      }
    }
    if (!(nol > 0)) continue;
    const float d = sqrt(d2);
    RayDesc shadow;
    shadow.Origin = hit + n * bias;
    shadow.Direction = l;
    shadow.TMin = 0;
    shadow.TMax = d - b.w - kLampClearance;
    if (shadow.TMax > 0) {
      RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
      TraceScene(query, shadow, mask);
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) continue;
    }
    sum += b.xyz * (window * spot * nol / max(1.0, d2));
#if GATHER_TAG
    const float share = dot(b.xyz, float3(0.2126, 0.7152, 0.0722)) * (window * spot * nol / max(1.0, d2));
    if (share > g_tag_lamp_best) {
      g_tag_lamp_best = share;
      g_tag_lamp_d = d;
    }
#endif
  }
  return sum * (1 / 3.14159265);
}

// Stochastic 1-lamp RIS importance sampling for Monte Carlo ray hits (GatherRayAt): computes every cell lamp's
// unshadowed luminance weight in pure ALU, picks one lamp proportional to luminance (keeping only `pick_at` and
// `w_sum` live across the loop), then reloads just its position/colour to trace at most ONE shadow ray.
// Mathematically unbiased: since contrib = colour * S and w = dot(colour, luma) * S, S cancels in contrib / w.
float3 LampsOverPiStochastic(float3 hit, float3 n, float bias, uint mask, float3 pre, inout uint state) {
  if (lamp_count == 0) return 0;
  const uint grid = lamp_count * 64;
  const float4 origin = asfloat(LampsIn.Load4(grid));
  const uint4 dims = LampsIn.Load4(grid + 16);
  uint first = 0, count = lamp_count, entries = 0;
  if (dims.x != 0) {
    const int3 cell = int3(floor((hit - pre - origin.xyz) * origin.w));
    if (any(cell < 0) || any(cell >= int3(dims.xyz))) return 0;
    const uint2 list = LampsIn.Load2(grid + 32 + ((uint(cell.z) * dims.y + uint(cell.y)) * dims.x + uint(cell.x)) * 8);
    first = list.x;
    count = list.y >> 16;  // the cell's live lamps alone, listed first (build 45): a gone one lights nothing
    entries = grid + dims.w;
  }
  if (count == 0) return 0;
  uint pick_at = 0;
  float w_sum = 0;
  [loop] for (uint k = 0; k < count; ++k) {
    const uint i = dims.x != 0 ? LampsIn.Load(entries + (first + k) * 4) : k;
    const uint at = i * 64;
    const float4 a = asfloat(LampsIn.Load4(at));
    const float3 to = a.xyz + pre - hit;
    const float d2 = dot(to, to);
    const float x = d2 * a.w * a.w;
    if (!(x < 1)) continue;
    float window = saturate(1 - x * x);
    window *= window;
    const float4 b = asfloat(LampsIn.Load4(at + 16));
    if (!(window > 0) || d2 < b.w * b.w || !(d2 > 1e-4)) continue;
    const float lum = dot(b.xyz, float3(0.2126, 0.7152, 0.0722));
    if (!(lum > 0)) continue;
    const float4 c = asfloat(LampsIn.Load4(at + 32));
    const float3 l = to * rsqrt(d2);
    float spot = 1;
    if (c.w > -2) {
      spot = saturate((dot(l, c.xyz) - c.w) * asfloat(LampsIn.Load(at + 48)));
      spot *= spot;
      if (!(spot > 0)) continue;
    }
    float nol = dot(n, l);
    if (b.w > 0) {
      const float sin_a = sqrt(saturate(b.w * b.w / max(1.0, d2)));
      if (sin_a > max(1e-5, nol)) {
        const float wrap = max(-sin_a, nol) + sin_a;
        nol = wrap * wrap * 0.25 / sin_a;
      }
    }
    if (!(nol > 0)) continue;
    const float w = lum * (window * spot * nol / max(1.0, d2));
    w_sum += w;
    if (Random(state) * w_sum < w) pick_at = at;
  }
  if (!(w_sum > 0)) return 0;
  const float4 a = asfloat(LampsIn.Load4(pick_at));
  const float4 b = asfloat(LampsIn.Load4(pick_at + 16));
  const float3 to = a.xyz + pre - hit;
  const float d = length(to);
  const float tmax = d - b.w - kLampClearance;
  if (tmax > 0) {
    RayDesc shadow;
    shadow.Origin = hit + n * bias;
    shadow.Direction = to / max(d, 1e-4);
    shadow.TMin = 0;
    shadow.TMax = tmax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, shadow, mask);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0;
  }
  const float lum = dot(b.xyz, float3(0.2126, 0.7152, 0.0722));
  return b.xyz * (w_sum / (max(lum, 1e-20) * 3.14159265));
}
