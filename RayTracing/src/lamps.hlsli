// Stage 5's lamps (docs/plan.md, stage 5, "Lamps"; src/lamps.hpp): the game's local lights at a ray's hit, shared by
// the probes (probes.hlsl, Trace) and the tests' reference of every bounce (tests/gi_reference.hlsl, Paths). Each lamp
// as the game's radial light pixel shader lights a pixel (docs/recon.md, "The game's lights", decompiled): with d the
// distance to the light (cm), window = saturate(1 - (d^2 / r^2)^2)^2 and nothing inside the source sphere; a spot's
// saturate((dot(L, Direction) - cos outer) x scale)^2; N.L wrapped over the source sphere's horizon (Unreal's
// SphereHorizonCosWrap); irradiance = Color x window x spot x N.L / max(1, d^2). Seen through one shadow ray from the
// hit toward the light, stopped kLampClearance short of its source sphere where the game leaves the lamp unshadowed (a
// bulb inside a fitting of the environment's geometry would otherwise light nothing), and at the sphere where it does
// not (light_origin.hlsli, LampStop). A hit tests only the lamps its cell of the lamps' world grid lists
// (lamp_grid.hlsli), in the lamps' order, so its sum is the sum over every lamp.
// Include after scene_rays.hlsli; the includer declares, before including:
//   ByteAddressBuffer LampsIn;  // lamps::Lamp records, 64 bytes each, then their grid
//   uint lamp_count;            // how many
// SPDX-License-Identifier: MIT

#include "lamp_grid.hlsli"
#include "light_origin.hlsli"
#ifndef FF7RT_FILL_MASK  // (the includer's: what of `mask` shades a broad fill light; probes_common.hlsli)
#define FF7RT_FILL_MASK(mask) (mask)
#endif

static const float kLampClearance = 25;  // cm

// How far short of a lamp's middle a hit's shadow ray to it ends: `at` its record, `source_radius` its sphere's.
float LampStopOf(uint at, float source_radius) {
  return LampStop(source_radius, asfloat(LampsIn.Load(at + 60)), source_radius + kLampClearance);
}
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
  // The hit's cell: every lamp it lists, the gone ones' marks too.
  uint first, count, entries;
  if (!LampCell(hit - pre, false, first, count, entries)) return 0;
  for (uint k = 0; k < count; ++k) {
    const uint i = LampOfCell(entries, first, k);
    const uint at = i * 64;
    const float4 a = asfloat(LampsIn.Load4(at));  // position (world), inverse radius
    const float3 to = TranslateLight(a.xyz, pre) - hit;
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
    if ((LampsIn.Load(at + 52) & FF7RT_LAMP_MARKED) != 0) marked = true;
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
    shadow.TMax = d - LampStopOf(at, b.w);
    if (shadow.TMax > 0) {
      RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
      TraceScene(query, shadow, mask);
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) continue;
    }
    const float3 emission = b.xyz * AngularEmission(LampsIn.Load(at + 56), l);
    sum += emission * (window * spot * nol / max(1.0, d2));
#if GATHER_TAG
    const float share = dot(emission, float3(0.2126, 0.7152, 0.0722)) * (window * spot * nol / max(1.0, d2));
    if (share > g_tag_lamp_best) {
      g_tag_lamp_best = share;
      g_tag_lamp_d = d;
    }
#endif
  }
  return sum * (1 / 3.14159265);
}

// Whether a lamp's mark tells of a cut among the last `since` of the `shots` so far (lamp_marks.h).
bool LampCutSince(uint mark, uint shots, uint since) {
  return (mark & FF7RT_LAMP_CUT) != 0 && ((shots - (mark >> FF7RT_LAMP_SHOT_SHIFT)) & 255u) < since;
}

// Stochastic 1-lamp RIS importance sampling for Monte Carlo ray hits (GatherRayAt, BounceUpdate & ProbeTrace):
// evaluates up to 16 cell lamps ordered by 32 B L1 sectors (early range + back-face reject before touching sector 2),
// picks one lamp proportional to luminance, then traces at most ONE shadow ray.
// Mathematically unbiased: since contrib = colour * S and w = dot(colour, luma) * S, S cancels in contrib / w.
// `marks` with `check_marks`: FF7RT_LAMP_MARKED where the hit is within the reach of a lamp that has it, FF7RT_LAMP_CUT
// where one came, went or changed at a cut among the last `since` of the `shots` so far.
float3 LampsOverPiStochastic(float3 hit, float3 n, float bias, uint mask, float3 pre, inout uint state,
                             out uint marks, bool check_marks = false, uint shots = 0, uint since = 0) {
  marks = 0;
  uint first, count, entries;
  if (!LampCell(hit - pre, !check_marks, first, count, entries) || count == 0) return 0;
  static const uint kMaxStochasticLamps = 16u;
  const bool all_in_cell = count <= kMaxStochasticLamps;
  const uint iters = all_in_cell ? count : kMaxStochasticLamps;
  const float inv_pdf = all_in_cell ? 1.0 : float(count) * (1.0 / float(kMaxStochasticLamps));
  uint pick_at = 0;
  float w_sum = 0;
  [loop] for (uint k = 0; k < iters; ++k) {
    const uint idx = all_in_cell ? k : min(uint(Random(state) * float(count)), count - 1u);
    const uint i = LampOfCell(entries, first, idx);
    const uint at = i * 64;
    // Load first 32 B L1 sector (a: pos+inv_r, b: color+source_radius) and reject range/back-face before touching c/d.
    const float4 a = asfloat(LampsIn.Load4(at));
    const float3 to = TranslateLight(a.xyz, pre) - hit;
    const float d2 = dot(to, to);
    const float x = d2 * a.w * a.w;
    if (!(x < 1)) continue;
    const float4 b = asfloat(LampsIn.Load4(at + 16));
    if (d2 < b.w * b.w || !(d2 > 1e-4)) continue;
    if (check_marks) {
      const uint mark = LampsIn.Load(at + 52);
      marks |= (mark & FF7RT_LAMP_MARKED) | (LampCutSince(mark, shots, since) ? FF7RT_LAMP_CUT : 0u);
    }
    const float lum = dot(b.xyz, float3(0.2126, 0.7152, 0.0722));
    if (!(lum > 0)) continue;
    const float3 l = to * rsqrt(d2);
    float nol = dot(n, l);
    if (b.w > 0) {
      const float sin_a = sqrt(saturate(b.w * b.w / max(1.0, d2)));
      if (sin_a > max(1e-5, nol)) {
        const float wrap = max(-sin_a, nol) + sin_a;
        nol = wrap * wrap * 0.25 / sin_a;
      }
    }
    if (!(nol > 0)) continue;
    float window = saturate(1 - x * x);
    window *= window;
    if (!(window > 0)) continue;
    const float4 c = asfloat(LampsIn.Load4(at + 32));
    float spot = 1;
    if (c.w > -2) {
      spot = saturate((dot(l, c.xyz) - c.w) * asfloat(LampsIn.Load(at + 48)));
      spot *= spot;
      if (!(spot > 0)) continue;
    }
    const float eff_d2 = max(d2, max(100.0, b.w * b.w * 2.25));
    const float w = lum * (window * spot * nol / eff_d2);
    w_sum += w;
    if (Random(state) * w_sum < w) pick_at = at;
  }
  w_sum *= inv_pdf;
  if (!(w_sum > 0)) return 0;
  const float4 a = asfloat(LampsIn.Load4(pick_at));
  const float4 b = asfloat(LampsIn.Load4(pick_at + 16));
  const float3 to = TranslateLight(a.xyz, pre) - hit;
  const float d = length(to);
  const float tmax = d - LampStopOf(pick_at, b.w);
  const uint blocks = asfloat(LampsIn.Load(pick_at + 60)) > 0 ? FF7RT_FILL_MASK(mask) : mask;
  if (tmax > 0 && blocks != 0) {
    RayDesc shadow;
    shadow.Origin = hit + n * bias;
    shadow.Direction = to / max(d, 1e-4);
    shadow.TMin = 0;
    shadow.TMax = tmax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, shadow, blocks);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return 0;
  }
  const float lum = dot(b.xyz, float3(0.2126, 0.7152, 0.0722));
  // Hue-preserving firefly cap on secondary-bounce lamp hits so tiny 5-7 cm multi-million-candela bar/cabinet lamps
  // cannot inject 20k-90k nit single-frame spikes into 1-spp GI or bounce-cache cells.
  const float clamped_w = min(w_sum * (1.0 / 3.14159265), 400.0);
  const float3 emission = b.xyz * AngularEmission(LampsIn.Load(pick_at + 56), to / max(d, 1e-4));
  return emission * (clamped_w / max(lum, 1e-20));
}

float3 LampsOverPiStochastic(float3 hit, float3 n, float bias, uint mask, float3 pre, inout uint state) {
  uint no_marks;
  return LampsOverPiStochastic(hit, n, bias, mask, pre, state, no_marks);
}
