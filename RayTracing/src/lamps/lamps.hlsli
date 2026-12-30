// Stage 5's lamps (docs/plan.md, stage 5, "Lamps"; src/lamps/lamps.hpp): the game's local lights at a ray's hit, shared by
// the probes (probes.hlsl, Trace) and the tests' reference of every bounce (tests/gi_reference.hlsl, Paths). Each lamp
// as the game's radial light pixel shader lights a pixel (docs/recon.md, "The game's lights", decompiled): with d the
// distance to the light (cm), window = saturate(1 - (d^2 / r^2)^2)^2 and nothing inside the source sphere; a spot's
// saturate((dot(L, Direction) - cos outer) x scale)^2; N.L wrapped over the source sphere's horizon (Unreal's
// SphereHorizonCosWrap); irradiance = Color x window x spot x N.L / max(1, d^2), and what a lamp has been given beside
// its own light (lamp_light.hlsli). Seen through one shadow ray from the hit toward the light, stopped kLampClearance
// short of its source sphere where the game leaves the lamp unshadowed (a bulb inside a fitting of the environment's
// geometry would otherwise light nothing), and at the sphere where it does not (light_origin.hlsli, LampStop).
// Hits on moving surfaces sample the projected source for visibility (LampsOverPiStochastic). A hit
// tests only the lamps its cell of the lamps' world grid lists (lamp_grid.hlsli).
// Include after scene_rays.hlsli; the includer declares, before including:
//   ByteAddressBuffer LampsIn;  // lamps::Lamp records, 64 bytes each, then their grid
//   uint lamp_count;            // how many
// SPDX-License-Identifier: MIT

#include "lamps/lamp_grid.hlsli"
#include "lighting/ggx.hlsli"
#include "lamps/lamp_light.hlsli"
#include "lighting/light_origin.hlsli"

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
  LampLists cell;
  if (!LampCell(hit - pre, cell)) return 0;
  for (uint k = 0; k < cell.all; ++k) {
    const uint at = LampOfCell(cell, k) * 64;
    const float4 a = asfloat(LampsIn.Load4(at));  // position (world), inverse radius
    const float3 to = TranslateLight(a.xyz, pre) - hit;
    const float d2 = dot(to, to);
    const float x = d2 * a.w * a.w;
    if (!(x < 1)) continue;  // outside its radius: the rest of its record not read (lamps build 4)
    const float4 b = asfloat(LampsIn.Load4(at + 16));  // colour, source radius
    const float4 c = asfloat(LampsIn.Load4(at + 32));  // direction (a spot's, toward the light), the outer cosine
    const float scale = asfloat(LampsIn.Load(at + 48));
    // A found fixture gives only the soft light, even inside its measured source (as in AddedFrom).
    const float own = LampOwnReach(c, scale, a.w);
    if ((own > 0 && d2 < b.w * b.w) || !(d2 > 1e-4)) continue;
    const float light = LampWindow(d2, own) / max(1.0, d2) + LampAdded(d2, c, scale, a.w);
    if (!(light > 0)) continue;
    const float3 l = to * rsqrt(d2);
    float spot = 1;
    if (c.w > -2) {
      spot = saturate((dot(l, c.xyz) - c.w) * scale);
      spot *= spot;
      if (!(spot > 0)) continue;
    }
    if ((LampsIn.Load(at + 52) & FF7RT_LAMP_MARKED) != 0) marked = true;
    if (!any(b.xyz > 0)) continue;  // gone: its mark alone
    float nol = dot(n, l);
    if (own > 0 && b.w > 0) {  // the source sphere's horizon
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
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT || ThroughCrack(shadow, mask)) continue;
    }
    const float3 emission = b.xyz * AngularEmission(LampsIn.Load(at + 56), l);
    sum += emission * (light * spot * nol);
#if GATHER_TAG
    const float share = dot(emission, float3(0.2126, 0.7152, 0.0722)) * (light * spot * nol);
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

// What is left of so many nits held to `most`: half of `most` as it comes, of the rest ever less, never more than `most`.
float HeldTo(float nits, float most) {
  const float knee = 0.5 * most;
  return nits > knee ? most - knee * exp(1 - nits / knee) : nits;
}

// The light a lamp has beside its own, at a surface.
struct AddedAt {
  float3 colour;  // the lamp's
  float share;    // what a surface that faces it has for each unit of that, were nothing in its way (0: none)
  float3 l;       // toward it
  float nol;      // the surface's normal on that
  float wide;     // the sine of half the angle its source takes up from here
  float gleams;   // how much of it shows in what shines (1: all)
};

// Of the lamp whose record is `at`, on a surface at `hit` (translated world) that faces `n`. `most`: the lamp is as much
// weaker for this surface as it must be to bring one that faces it no more than this, by its strongest colour (nits over
// pi; 0: as it is). So what stands near it is shaded as round as anything.
AddedAt AddedFrom(uint at, float3 hit, float3 n, float3 pre, float most) {
  AddedAt a = (AddedAt)0;
  const float4 place = asfloat(LampsIn.Load4(at));
  const float3 to = TranslateLight(place.xyz, pre) - hit;
  const float d2 = dot(to, to);
  a.l = to * rsqrt(max(d2, 1e-4));
  a.nol = dot(n, a.l);
  if (!(d2 * place.w * place.w < 1) || !(a.nol > 0)) return a;
  const float4 c = asfloat(LampsIn.Load4(at + 32));
  a.colour = asfloat(LampsIn.Load3(at + 16));
  a.share = LampAdded(d2, c, asfloat(LampsIn.Load(at + 48)), place.w);
  a.wide = sqrt(saturate(c.y / max(d2 + c.y, 1e-4)));
  a.gleams = c.z;
  if (most > 0) {
    const float strongest = max(max(a.colour.r, max(a.colour.g, a.colour.b)) / 3.14159265, 1e-20);
    a.share = HeldTo(a.share * strongest, most) / strongest;
  }
  return a;
}

// How a surface shines (ggx.hlsli), for that light.
struct Shine {
  float3 v;    // toward the eye
  float nov;   // the normal on that
  float f0;
  float alpha;  // its roughness squared; 0: it does not shine
  float matt;   // how much of the light on it its own colour gives back
};
Shine NoShine() {
  Shine s = (Shine)0;
  s.matt = 1;
  return s;
}

// What of that light a surface that faces `n` throws to the eye as a gleam, for each unit of what one that faces the lamp
// has: GGX's lobe, wider by the angle the lamp's source takes up, so that a large lamp close by is a large soft gleam and
// never a spark (the engine's own rule for its area lights; Karis, "Real Shading in Unreal Engine 4", and its New_a2).
float GleamOf(Shine s, float3 n, AddedAt a) {
  if (!(s.alpha > 0) || !(a.share > 0)) return 0;
  const float3 h = normalize(s.v + a.l);
  const float voh = saturate(dot(s.v, h));
  const float wide = sqrt(s.alpha * s.alpha + 0.25 * a.wide * (3 * s.alpha + a.wide) / (voh + 1e-3));
  const float m = 1 - voh, m2 = m * m;
  const float fresnel = s.f0 + (1 - s.f0) * (m2 * m2 * m);
  const float g2 = 1 / (1 + SmithLambda(s.nov, s.alpha) + SmithLambda(a.nol, s.alpha));
  return a.gleams * fresnel * GgxD(saturate(dot(n, h)), min(wide, 1)) * g2 / (4 * s.nov);
}

// Stochastic 1-lamp RIS importance sampling for Monte Carlo ray hits (GatherRayAt, BounceUpdate & ProbeTrace):
// evaluates up to 16 cell lamps ordered by 32 B L1 sectors (early range + back-face reject before touching sector 2),
// picks one lamp proportional to luminance, then traces at most ONE shadow ray.
// Mathematically unbiased: since contrib = colour * S and w = dot(colour, luma) * S, S cancels in contrib / w.
// Those are the lamps' own light; beside them kAddedAtHit of the lamps with another, drawn as the cell has them.
// `marks` with `check_marks`: FF7RT_LAMP_MARKED where the hit is within the reach of a lamp that has it, FF7RT_LAMP_CUT
// where one came, went or changed at a cut among the last `since` of the `shots` so far.
#if BOUNCE_UPDATE
static uint g_lamp_marks = 0;  // of the lamps that reached the points asked for (bounce_watch.hlsli)
#endif
float3 LampsOverPiStochastic(float3 hit, float3 n, float bias, uint mask, float3 pre, inout uint state,
                             out uint marks, bool check_marks = false, uint shots = 0, uint since = 0) {
  marks = 0;
  LampLists cell;
  if (!LampCell(hit - pre, cell) || cell.all == 0) return 0;
#if BOUNCE_UPDATE
  if (cell.all > cell.plain + cell.lifted)  // (some are gone: one of them)
    g_lamp_marks |= LampsIn.Load(LampOfCell(cell, cell.all - 1) * 64 + 52);
#endif
  const uint count = check_marks ? cell.all : cell.own;
  static const uint kMaxStochasticLamps = 16u, kAddedAtHit = 1u;
  const bool all_in_cell = count <= kMaxStochasticLamps;
  const uint iters = all_in_cell ? count : kMaxStochasticLamps;
  const float inv_pdf = all_in_cell ? 1.0 : float(count) * (1.0 / float(kMaxStochasticLamps));
  uint pick_at = 0;
  float w_sum = 0;
  [loop] for (uint k = 0; k < iters; ++k) {
    const uint idx = all_in_cell ? k : min(uint(Random(state) * float(count)), count - 1u);
    const uint at = LampOfCell(cell, idx) * 64;
    // Load first 32 B L1 sector (a: pos+inv_r, b: color+source_radius) and reject range/back-face before touching c/d.
    const float4 a = asfloat(LampsIn.Load4(at));
    const float3 to = TranslateLight(a.xyz, pre) - hit;
    const float d2 = dot(to, to);
    const float x = d2 * a.w * a.w;
    if (!(x < 1)) continue;
    const float4 b = asfloat(LampsIn.Load4(at + 16));
    if (d2 < b.w * b.w || !(d2 > 1e-4)) continue;
#if BOUNCE_UPDATE
    g_lamp_marks |= LampsIn.Load(at + 52);
#endif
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
    const float4 c = asfloat(LampsIn.Load4(at + 32));
    const float scale = asfloat(LampsIn.Load(at + 48));
    const float window = LampWindow(d2, LampOwnReach(c, scale, a.w));
    if (!(window > 0)) continue;
    float spot = 1;
    if (c.w > -2) {
      spot = saturate((dot(l, c.xyz) - c.w) * scale);
      spot *= spot;
      if (!(spot > 0)) continue;
    }
    const float eff_d2 = max(d2, max(100.0, b.w * b.w * 2.25));
    const float w = lum * (window * spot * nol / eff_d2) * inv_pdf;
    w_sum += w;
    if (Random(state) * w_sum < w) pick_at = at;
  }
  [loop] for (uint j = 0; j < kAddedAtHit && cell.lifted != 0; ++j) {
    float chance;
    const uint k = LiftedOfCell(cell, (float(j) + Random(state)) / kAddedAtHit, chance);
    const uint at = LampOfCell(cell, cell.plain + k) * 64;
    const AddedAt a = AddedFrom(at, hit, n, pre, 0);
    const float w = a.share * a.nol * dot(a.colour, float3(0.2126, 0.7152, 0.0722)) / (chance * kAddedAtHit);
    if (!(w > 0)) continue;
#if BOUNCE_UPDATE
    g_lamp_marks |= LampsIn.Load(at + 52);
#endif
    w_sum += w;
    if (Random(state) * w_sum < w) pick_at = at;
  }
  if (!(w_sum > 0)) return 0;
  const float4 a = asfloat(LampsIn.Load4(pick_at));
  const float4 b = asfloat(LampsIn.Load4(pick_at + 16));
  const float3 to = TranslateLight(a.xyz, pre) - hit;
  const float d = length(to);
  const float stop = LampStopOf(pick_at, b.w);
  float tmax = d - stop;
  if (tmax > 0) {
    RayDesc shadow;
    shadow.Origin = hit + n * bias;
    shadow.Direction = to / d;
    // Moving hits (draws::kDynamic in the shadow mask) can see a sliver of a broad lamp through a window.
    // A ray to its centre gave them the whole lamp or none. In Chapter 14 the few hits that saw it lit
    // the helicopter ceiling in moving patches. Keep the lamp's power and cone. Sample visibility once
    // over its projected disc, uniformly in area, and stop at the same clearance sphere on every ray.
    if ((mask & 0x04u) != 0 && b.w > 0) {
      float3 t, bitangent;
      Basis(shadow.Direction, t, bitangent);
      const float r2 = Random(state) * b.w * b.w;
      const float phi = 2 * 3.14159265 * Random(state);
      // The perpendicular distance from the sampled ray to the lamp centre is sqrt(r2).
      const float along = sqrt(max(0, d * d - r2));
      shadow.Direction = (along * shadow.Direction + sqrt(r2) * (cos(phi) * t + sin(phi) * bitangent)) / d;
      tmax = along - sqrt(max(0, stop * stop - r2));
    }
    shadow.TMin = 0;
    shadow.TMax = tmax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, shadow, mask);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT || ThroughCrack(shadow, mask)) return 0;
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

// The light that a surface at `hit` (translated world, facing `n`) has of one of the lamps beside their own, over pi, and
// the `gleam` of it that the eye sees in the surface (nits), were nothing in its way; `at` its record, AddedSeen whether
// it comes. Drawn from `picks` of the cell's by what each brings here; where the cell has no more than so many, from them
// all. Half of the picks go as often to a lamp as it lights the cell, half to any: the lamp that gleams in a floor is the
// one that stands behind it, and seldom the nearest. `most`: AddedFrom.
bool AddedLight(float3 hit, float3 n, float3 pre, uint picks, float most, Shine shine, inout uint state, out uint at,
                out float3 light, out float3 gleam) {
  at = 0;
  light = gleam = 0;
  LampLists cell;
  if (!LampCell(hit - pre, cell) || cell.lifted == 0) return false;
  const bool all = cell.lifted <= picks;
  const uint by_light = (picks + 1) / 2;
  float sum = 0, its = 0, matt = 0, gleams = 0;
  float3 colour = 0;
  [loop] for (uint k = 0; k < (all ? cell.lifted : picks); ++k) {
    float chance = 1;
    uint one;
    if (all) {
      one = LampOfCell(cell, cell.plain + k) * 64;
    } else {
      uint entry;
      if (k < by_light) {
        entry = LiftedOfCell(cell, (float(k) + Random(state)) / by_light, chance);
      } else {
        entry = min(uint((float(k - by_light) + Random(state)) / (picks - by_light) * cell.lifted), cell.lifted - 1);
        chance = LiftedShare(cell, entry);
      }
      // (How many of the picks go to this lamp in the mean, whichever way it came.)
      chance = by_light * chance + float(picks - by_light) / cell.lifted;
      one = LampOfCell(cell, cell.plain + entry) * 64;
    }
    const AddedAt a = AddedFrom(one, hit, n, pre, most);
    if (!(a.share > 0)) continue;
    const float diffuse = a.share * a.nol / 3.14159265, shines = a.share * GleamOf(shine, n, a);
    const float w = dot(a.colour, float3(0.2126, 0.7152, 0.0722)) * (shine.matt * diffuse + shines);
    if (!(w > 0)) continue;
    sum += w / chance;
    if (Random(state) * sum < w / chance) {
      at = one;
      its = w;
      colour = a.colour;
      matt = diffuse;
      gleams = shines;
    }
  }
  if (!(its > 0)) return false;
  const float3 to = TranslateLight(asfloat(LampsIn.Load3(at)), pre) - hit;
  colour *= AngularEmission(LampsIn.Load(at + 56), normalize(to)) * (sum / its);
  light = colour * matt;
  gleam = colour * gleams;
  return true;
}

// Whether a ray from `origin` reaches that lamp: a point of its glass, a disc of this radius (cm), so that the shadows
// that its light throws have an edge as soft as a lantern's.
static const float kAddedDisc = 12;
bool AddedSeen(uint at, float3 origin, float3 pre, uint mask, inout uint state) {
  const float3 to = TranslateLight(asfloat(LampsIn.Load3(at)), pre) - origin;
  const float3 l = to * rsqrt(max(dot(to, to), 1e-4));
  float3 t, b;
  Basis(l, t, b);
  const float r = kAddedDisc * sqrt(Random(state)), turn = 6.2831853 * Random(state);
  const float3 target = to + r * (cos(turn) * t + sin(turn) * b);
  const float d = length(target), reach = d - max(LampStopOf(at, asfloat(LampsIn.Load(at + 28))), kAddedDisc);
  if (!(reach > 0)) return true;
  RayDesc shadow;
  shadow.Origin = origin;
  shadow.Direction = target / d;
  shadow.TMin = 0;
  shadow.TMax = reach;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, shadow, mask);
  return query.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(shadow, mask);
}
