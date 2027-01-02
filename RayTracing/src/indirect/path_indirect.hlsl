// Stage 7 Software-SER 3-pass PathIndirect (shared probes root signature; src/indirect/probes.cpp):
//   Pass 1 (PATH_INDIRECT_BASE): full-res 1-ray SHaRC environment diffuse + 2-queue warp compaction
//     ([0..n_pixels) glossy/metallic specular; [n_pixels..2*n_pixels) character diffuse).
//   Pass 2a (PATH_INDIRECT_SPEC): compacted glossy/metallic specular (exact GGX VNDF + direct sun/RIS lamps +
//     DDGI far-field + 2nd-bounce metallic continuation + fractional sky handoff to Composite).
//   Pass 2b (PATH_INDIRECT_CHAR): character diffuse (more rays on skin, rough-spec reuse).
//   Pass 3 (PATH_ADDED): at each of the base pass's pixels the light that the lamps have beside their own
//     (lamp_light.hlsli), with its gleam in a rough surface, its ray kept by a roulette on that light against
//     ours there (beside 2a and 2b: the pixels it writes are the base pass's alone).
// What they write is what the picture shows: our light, and nothing of the artists' (shown_light.hlsli).
// SPDX-License-Identifier: MIT

#include "indirect/probes_common.hlsli"

#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
#include "indirect/pixel_lists.hlsli"
#include "capture/capture_tests.hlsli"
#include "lighting/game_surface.hlsli"
#include "lighting/ggx.hlsli"

// Independent RT presets share the indirect dispatch only while both effects are enabled.
bool JointRt() { return (rays_and_frame & 64u) != 0; }
bool HighGloss() { return (rays_and_frame & 128u) != 0; }
uint GlossyTier() { return JointRt() ? (HighGloss() ? 2u : 1u) : (rays_and_frame >> 4) & 3u; }

#include "water/glossy.hlsli"
// For the tests that show two forms in every frame of a film (tools/film.py --squares): the colour of the square that
// the pixel `id` of the view is in, 0 even (column and row adding up even), 1 odd. The squares are reflections.hlsl's
// for the hold (kHeldSquares across the view).
static const uint kTestSquares = 30;
uint TestSquare(uint2 id, uint2 rect_size) {
  const uint2 square = id * kTestSquares / rect_size.x;
  return (square.x ^ square.y) & 1u;
}
// How many lamps a pixel weighs for the light that they have beside their own (lamps.hlsli, AddedLight), more where they
// gleam in it, and its ray to the one it takes: traced always where that light makes the pixel `level` brighter (nits),
// else as seldom as it brings less than that, `least` of the times at the least, and what it brings then by so much more.
//   `held` (nits, by its strongest colour; 0: as it is): for this surface a lamp is no stronger than brings one that faces
// it so much. For people that is kPeopleMost of the picture's white. A room needs a fire as strong as it looks, and that
// burns out whoever is within 3 m of it: 65% of Cloud's skin at 1 m, none of it so (the saved inn, 2026-12-28).
static const uint kAddedPicks = 4, kGleamPicks = 8;
static const float kPeopleMost = 0.8;
bool LampsLiftedHere() { return (probe_flags & kLampsLifted) != 0; }
// `gleam`: what of it shines in the surface (`shine`), as the reflection's record holds light (KeepReflection).
float3 AddedHere(float3 surface, float3 normal, float3 origin, uint mask, float level, float least, float held,
                 Shine shine, float mean_weight, inout uint state, out float3 gleam) {
  gleam = 0;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  uint lamp;
  float3 added, shines;
  if (!AddedLight(surface, normal, pre, shine.alpha > 0 ? kGleamPicks : kAddedPicks, held, shine, state, lamp, added,
                  shines))
    return 0;
  const float brings = shine.matt * Luminance(added) + Luminance(shines);
  const float keep = level > 0.0 ? clamp(brings / level, least, 1.0) : 1.0;
  if (!(Random(state) < keep) || !AddedSeen(lamp, origin, pre, mask, state)) return 0;
  gleam = shines / (keep * mean_weight);
  return added / keep;
}
// How a surface shines for that light: `v` toward the eye, its roughness and its reflectance as the composite has them.
// `matt`: what its own colour gives back, for those that have one (the passes do not read it).
static const float kMattHere = 0.3;
Shine ShineOf(float3 normal, float3 v, float roughness, float f0, float matt) {
  Shine s;
  s.v = v;
  s.nov = max(1e-5, abs(dot(normal, v)));
  s.f0 = f0;
  s.alpha = max(roughness * roughness, 1e-4);
  s.matt = matt;
  return s;
}
#if !PATH_ADDED
// What the day is raised by at each pixel (EyeRaise), which the first pass keeps for those after it: a word a pixel, where
// the game form has its list of them.
void KeepRaise(uint idx, float raise) { Out.Store(kSpecListOffset + idx * 4u, asuint(raise)); }
float KeptRaise(uint idx) { return asfloat(Out.Load(kSpecListOffset + idx * 4u)); }
#endif
// The light that the lamps' second light is weighed against (nits), for how seldom its ray is worth tracing: ours on the
// pixel, and no less than what is hardly seen in the picture.
float AddedAgainst(float3 ours) { return clamp(max(Luminance(ours), 0.02 / max(pre_exposure, 1e-9)), 0.0, 60000.0); }

#if PATH_INDIRECT_SPEC
#include "indirect/path_trace.hlsli"

float PathEmissiveCap(bool emissive_on, uint model, uint emissive_code, float alpha, bool is_char) {
  if (!emissive_on || model == kGameHair) return 0.0;
  if (emissive_code == 31u) return 1e6;
  const float scale = (emissive_code > 0u ? float(emissive_code) : 16.0) * (1.0 / 16.0);
  const float cap = min(120.0 * scale, (0.10 * scale) / (alpha * alpha + 0.0004));
  return is_char ? min(cap, 6.0 * scale) : cap;
}
#endif

#if PATH_INDIRECT_BASE
#ifndef PAIRS
#define PAIRS 0  // 1 replays the old RT Performance pairing for comparison captures.
#endif

// The diffuse colour RoughRay takes a surface to have (the passes do not read the base colour), and the least and
// the most of the frames it gives the lobe.
#ifndef ROUGH_ALBEDO
#define ROUGH_ALBEDO 0.3
#endif
static const float kRoughLobeLeast = 0.1, kRoughLobeMost = 0.6;
static const uint kPairBlock = 4u * kPairEvery;  // (PairAt)

// What the rays of a rough pixel are drawn by and count for (RoughRay): `v` to the camera and the ray `l`, both with the
// surface's normal as z. Gives the density RoughRay draws `l` by, over directions.
struct RoughLobes {
  float alpha, f0, mean_weight, share;
};

RoughLobes RoughLobesOf(float roughness, float f0, float nov) {
  RoughLobes r;
  r.alpha = max(roughness * roughness, 1e-4);
  r.f0 = f0;
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  r.mean_weight = max(f0 * (e - bias) + bias, 1e-4);
  const float factor = saturate((1 + f0 * ((1 - e) / e)) * r.mean_weight);
  r.share = clamp(factor / (ROUGH_ALBEDO + factor), kRoughLobeLeast, kRoughLobeMost);
  return r;
}

// `cosine`: the diffuse light's own density there; `gleam`: the specular light's, over the lobe's mean weight.
float RoughDensity(RoughLobes r, float3 v, float3 l, out float cosine, out float gleam) {
  // The lobe's density at l: its own, and that of the reflection below the plane that mirrors onto l (a visible
  // normal gives it while the half vector of v and that reflection is above the plane).
  const float3 half_vector = normalize(v + l);
  float lobe = GgxVndfPdf(half_vector.z, v.z, r.alpha);
  if (v.z > l.z) lobe += GgxVndfPdf(normalize(float3(v.xy + l.xy, v.z - l.z)).z, v.z, r.alpha);
  cosine = l.z / kPi;
  gleam = GgxBrdfCos(r.f0, r.alpha, v.z, l.z, half_vector.z, dot(v, half_vector)).x / r.mean_weight;
  return r.share * lobe + (1 - r.share) * cosine;
}

// Hash each pixel, frame and sample separately. RR expects low spatial and temporal
// correlation in noisy input (DLSS-RR Integration Guide, section 3.5).
uint ScenerySeedAt(uint2 pixel, uint frame, uint i) {
  return Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(0xA0E1u + i))));
}

uint ScenerySeed(uint2 id, uint frame, uint i) {
  return ScenerySeedAt(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id, frame, i);
}

float2 ScenerySample(uint2 id, uint frame, uint h0, uint h1, bool paired = PAIRS != 0) {
  const float2 u = UnitPoint(uint2(h0, h1));
  if (!paired) return u;
  // Historical capture control only. Both endpoints share one stratum of the 3x3 pattern.
  const uint2 tile = id / kPairBlock;
  const uint seed = Hash((tile.x | (tile.y << 16)) ^ Hash(frame ^ 0x12711CEFu));
  const uint2 shift = uint2(seed >> 16, seed & 65535u);
  const uint2 cell = (id.xx + uint2(1u, 2u) * id.yy + shift) % 3u;
  return min((float2(cell) + u) * (1.0 / 3.0), asfloat(0x3F7FFFFFu));
}

#include "indirect/daylight_sampling.hlsli"

// Each ray on a rough dielectric samples both its diffuse and its specular light. Choose from the GGX lobe's
// visible normals for a share of the rays (a reflection below the shading plane mirrored above it), otherwise
// sample the cosine distribution. The share estimates how much of the outgoing light is specular, using the
// composite's factor and a diffuse albedo of ROUGH_ALBEDO. This makes the combined weight nearly independent
// of direction. Each weight is its lobe's density over the mixture density, with spec_weight also divided by
// the mean weight of the specular lobe (GgxMeanWeight).
float3 RoughRay(SurfaceRays s, uint2 id, uint frame, float roughness, float f0, uint4 hints,
                out float diff_weight, out float spec_weight, uint i = 0) {
  const uint h0 = ScenerySeed(id, frame, i);
  const uint h1 = Hash(h0), h2 = Hash(h1);
  const bool single = ((rays_and_frame >> 1) & 7u) == 0;
  const float2 u = single ? ScenerySample(id, frame, h0, h1)
                          : float2(h0 >> 8, h1 >> 8) * (1.0 / 16777216.0);
  const float3 to_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  const float nov = max(1e-5, abs(dot(s.normal, to_camera)));
  const float3 v = float3(dot(to_camera, s.tangent), dot(to_camera, s.bitangent), nov);
  const RoughLobes lobes = RoughLobesOf(roughness, f0, nov);
  float3 l;
  if (float(h2 >> 8) * (1.0 / 16777216.0) < lobes.share) {
    const float3 m = SampleGgxVndf(v, lobes.alpha, u);
    l = 2.0 * dot(v, m) * m - v;
    l.z = abs(l.z);
  } else {
    const float phi = 2 * kPi * u.x, r = sqrt(u.y);
    l = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1 - u.y)));
  }
  l.z = max(l.z, 1e-4);
  l = normalize(l);
  float cosine, gleam;
  float2 mixture = float2(1, 0);
  if (any(hints)) mixture = SampleDaylight(s, hints, h2, l);
  const float density = mixture.x * RoughDensity(lobes, v, l, cosine, gleam) + mixture.y;
  diff_weight = cosine / density;
  spec_weight = gleam / density;
  float3 direction = normalize(l.x * s.tangent + l.y * s.bitangent + l.z * s.normal);
  // Under the geometric surface (a normal map's tilt): mirrored above it for the diffuse light, as RayDirectionOf's;
  // no specular light from there, as PathIndirectSpec's rays and the reference's have none (the surface's own
  // shape is in the way).
  const float below = dot(direction, s.geometric);
  if (below < 0) {
    direction -= 2 * below * s.geometric;
    spec_weight = 0;
  }
  return direction;
}

// Stratify the two or four rays within each pixel independently. Keep all
// halves or quadrants covered without a shared screen-space rotation.
float3 SectorRay(SurfaceRays s, uint2 pixel, uint frame, uint i, uint n) {
  if (n != 4 && n != 2) return RayDirectionStratified(s, pixel, frame, i, n);
  const uint rot = Hash((pixel.x | (pixel.y << 16)) ^ Hash(frame ^ 0x726C7355u));
  const uint pixel_seed = Hash((pixel.x | (pixel.y << 16)) ^ Hash(frame ^ 0xf150d21fu));
  const uint h = Hash(pixel_seed ^ Hash(i ^ 0xc3db5349u));
  const uint cell = (rot + i) & (n - 1u);
  const float2 jitter = float2(h >> 8, Hash(h) >> 8) * (1.0 / 16777216.0);
  const uint a = cell & 1u, r = cell >> 1;
  const uint x = n == 2 ? a : (a << 1) | (r ^ ((pixel_seed >> a) & 1u));
  const uint y = (r << 1) | (a ^ ((pixel_seed >> (r + 2u)) & 1u));
  const float2 u = float2(frac(float(rot >> 8) * (1.0 / 16777216.0) + (float(x) + jitter.x) / float(n)),
                          (float(y) + jitter.y) / float(n));
  return RayDirectionOf(s, u);
}

// Pictures for tests (the add-on's pt_debug, here samples_pitch's bits 28-31 as a number), in place of the scenery's
// diffuse light, the direct light and the reflections left out (direct_light.hlsl, reflections.hlsl):
//   2  where the diffuse rays end: red none met, green the front of a surface over 12 m off, blue the back of one
//   3  the same of a ray to the sun, the bounce cache's own: red where the sun is seen
//   4  the light of the rays that 2 shows red and green alone: what comes in from afar
//   8  the light the bounce cache has at the pixel's own surface, the sun's and the lamps' with it
//   9  what a ray from the camera brings back from there: the surface as our light's rays see it, over a grey's colour
//   10, 12  a light of 300 nits everywhere, no light: what puts the others in nits (12 is what the picture has besides
//      them, a dirty pane's haze; 9 over 8 is our scene's colour there)
static const float kFarEnd = 1200;
float3 RayEnd(float t) {
  return t < 0 ? float3(1, 0, 0) : g_first_face == 2u ? float3(0, 0, 1) : float3(0, t > kFarEnd ? 1 : 0, 0);
}
uint Picture() { return samples_pitch >> 28; }

// A pixel of the first pass: whether it is scenery with a ray of its own here (else a list's, or none), and how that
// ray serves its reflection too.
struct SceneryPixel {
  uint2 id;
  uint kind;  // DynamicSurfaceKind's
  bool ray, need_spec, reuse_rough_spec;
  float roughness, f0;
  float3 surface, normal;  // as SurfaceRaysAt's
  float raise;             // EyeRaise's
};

// What the pixel `id` of the view takes, put into the lists of the passes after this one where they light it.
SceneryPixel SceneryPixelAt(uint2 id, uint2 rect_size) {
  const uint n_pixels = rect_size.x * rect_size.y;
  const bool in_rect = id.x < rect_size.x && id.y < rect_size.y;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint idx = id.y * rect_size.x + id.x;
  // Where PathAdded's ray starts at the pixel (AddedStartAt): it has none until this pass gives it one.
  if (in_rect && LampsLiftedHere()) WorkBuf.Store2(AddedStartAt(n_pixels, idx), uint2(0u, 0u));

  SceneryPixel at;
  at.id = id;
  at.kind = 0u;
  at.need_spec = at.reuse_rough_spec = false;
  at.roughness = 1.0;
  at.f0 = 0.04;
  at.surface = at.normal = 0;
  at.raise = 1;
  float device_z = 0.0;
  bool valid = false;
  if (in_rect) {
    device_z = Depth.Load(int3(pixel, 0));
    if (device_z > 0.0) {
      valid = true;
    } else {
      Out.Store2(kSpecListOffset + n_pixels * 4u + idx * 8u, uint2(0u, 0u));
      Out.Store(kSpecListOffset + n_pixels * kSpecHitOffset + idx * 4u, asuint(65504.0));
    }
  }

  bool is_metal = false;
  bool more_rays = false;  // skin and eyes, and what is bright (PathIndirectChar)
  bool broad = false;
  if (valid) {
    at.surface = SurfaceAt(int2(pixel), device_z);
    at.normal = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1),
                           normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - at.surface));
    const float4 gb = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(gb.a * 255.0)) & 15u;
    const float metallic = GameMetallic(gb.r, model);
    at.roughness = max(0.04, GameRoughness(gb.b, model));
    const bool is_skin = GameSkin(model) || model == 2u;
    more_rays = FineDiffuse(model) || model == kGameHair || BrightPixel(int2(pixel));
    at.kind = (FineDiffuse(model) || model == kGameHair) ? 2u : DynamicSurfaceKind(at.surface);
    if (at.kind == 2u && !BodyPixel(int2(pixel), model)) {
      LampLists cell;
      broad = LampCell(at.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, cell) && cell.broad;
      more_rays = more_rays || broad;
    }
    at.raise = EyeRaise(at.surface, at.normal, at.kind != 0u, idx ^ rays_and_frame);
    is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
    // Where the game owns the reflection, devote the sample entirely to diffuse light.
    const bool trace = TakesReflection(model);
    at.need_spec = trace && OwnReflection(model, metallic, at.roughness, GlossyTier());
    at.reuse_rough_spec = trace && !at.need_spec;
    if (at.reuse_rough_spec) at.f0 = GameF0(GBufferA.Load(int3(pixel, 0)).a, metallic, model, 0.7).x;
  }

  // Glossy work owns [0, n_pixels). Character diffuse owns the other half.
  // Skin, eyes, hair and white cloth take extra rays. Pack those pixels from the far end
  // so the remaining clothes can finish independently. Each diffuse pixel belongs to at
  // most one list, even on frames entirely covered by characters.
  const bool is_char = at.kind == 2u;
  const bool defer_spec = valid && at.need_spec;
  const bool defer_char = valid && is_char && !is_metal;
  const uint packed_spec = id.x | (id.y << 15) | (is_char ? 0x40000000u : 0u) | (is_metal ? 0x80000000u : 0u);
  const uint packed_char = id.x | (id.y << 15) | (at.need_spec ? 0x40000000u : 0u) | (broad ? 0x80000000u : 0u);

  const uint s_lanes = WaveActiveCountBits(defer_spec), s_before = WavePrefixCountBits(defer_spec);
  uint s_base = 0;
  if (WaveIsFirstLane() && s_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt, s_lanes, s_base);
  s_base = WaveReadLaneFirst(s_base);
  if (defer_spec) WorkBuf.Store(kPixelListAt + (s_base + s_before) * 4, packed_spec);

  const bool regular = defer_char && !more_rays;
  const uint c_lanes = WaveActiveCountBits(regular), c_before = WavePrefixCountBits(regular);
  uint c_base = 0;
  if (WaveIsFirstLane() && c_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
  c_base = WaveReadLaneFirst(c_base);
  if (regular) WorkBuf.Store(kPixelListAt + (n_pixels + c_base + c_before) * 4, packed_char);

  const bool extra = defer_char && more_rays;
  const uint e_lanes = WaveActiveCountBits(extra), e_before = WavePrefixCountBits(extra);
  uint e_base = 0;
  if (WaveIsFirstLane() && e_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 8, e_lanes, e_base);
  e_base = WaveReadLaneFirst(e_base);
  if (extra) WorkBuf.Store(kPixelListAt + (2u * n_pixels - 1u - (e_base + e_before)) * 4, packed_char);

  if (valid) KeepRaise(idx, at.raise);
  at.ray = valid && !is_char && !is_metal;
  return at;
}

uint2 PixelOf(uint2 id) { return uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id; }

// What a diffuse ray brings the reflection of the pixel `id`, for the composite: its light, how much of the composite's
// own sky there (`sky`; under 0: none asked for), and how far off it met something (`first_t`; under 0: nothing).
void KeepReflection(uint2 id, uint2 rect_size, float3 light, float sky, float first_t) {
  const uint n_pixels = rect_size.x * rect_size.y, idx = id.y * rect_size.x + id.x;
  const float3 kept = min(light, 60000.0);
  const float w = sky >= 0.0 ? -(2.0 + min(sky, kSkyShareMax)) : 1.0;
  Out.Store2(kSpecListOffset + n_pixels * 4u + idx * 8u,
             uint2(f32tof16(kept.r) | (f32tof16(kept.g) << 16), f32tof16(kept.b) | (f32tof16(w) << 16)));
  Out.Store(kSpecListOffset + n_pixels * kSpecHitOffset + idx * 4u, asuint(first_t >= 0.0 ? first_t : 65504.0));
}

// Where PathAdded's ray starts at the pixel `id` (`off` from its surface), and our light there (AddedAgainst).
void KeepAddedStart(uint2 id, uint2 rect_size, float3 off, float3 ours) {
  WorkBuf.Store2(
      AddedStartAt(rect_size.x * rect_size.y, id.y * rect_size.x + id.x),
      uint2(f32tof16(off.x) | (f32tof16(off.y) << 16), f32tof16(off.z) | ((f32tof16(AddedAgainst(ours)) | 0x8000u) << 16)));
}

// The other pixel of a pair, where the pair's ray is for both.
struct Beside {
  SceneryPixel at;
  bool shares;
};

#if PAIRS
// The two pixels of the pair `pair` (half as many columns as the picture has), the first the one whose ray it is.
// They stand 2 * kPairEvery pixels apart, each block in a way of its own that is drawn anew in every frame: Ray
// Reconstruction takes one bright pixel for noise, but two near each other for something in the scene (docs/recon.md,
// "Two pixels, one ray"). (Blocks of 4 x 4 of every kPairEvery-th pixel.)
void PairAt(uint2 pair, uint frame, out uint2 first, out uint2 second) {
  const uint2 within = pair % kPairEvery;
  pair /= kPairEvery;
  static const uint2 kApart[5] = {uint2(2, 0), uint2(2, 1), uint2(2, 2), uint2(0, 2), uint2(1, 2)};
  const uint2 block = uint2(pair.x >> 1, pair.y >> 2);
  // Each offset in the 3x3 tile has its own permutation. A single draw for
  // all nine offsets lent the shade under a plant to a whole patch of path.
  // Both endpoints keep this offset, so the pairs still cover the block once.
  const uint salt = within.x * 0x8DA6B343u ^ within.y * 0xD8163841u;
  const uint drawn = Hash((block.x | (block.y << 16)) ^ Hash(frame ^ salt ^ 0x2C7E9D41u));
  const uint2 apart = kApart[(drawn >> 16) % 5u];
  // The first half of the block by the axis they are two apart on, then the pixel across.
  const uint2 at = apart.x == 2u ? uint2(pair.x & 1u, pair.y & 3u) : uint2((pair.x & 1u) | (pair.y & 2u), pair.y & 1u);
  const bool turned = ((drawn >> (at.y * 4u + at.x)) & 1u) != 0;
  first = block * 4u + (turned ? at ^ apart : at);
  second = block * 4u + (turned ? at : at ^ apart);
  first = first * kPairEvery + within;
  second = second * kPairEvery + within;
}

// The pixel `at` of a pair whose ray starts at `s`: it shares it where both lie on one surface.
Beside BesideOf(SceneryPixel at, SceneryPixel own, SurfaceRays s) {
  Beside b;
  b.at = at;
  b.shares = dot(at.normal, s.normal) > 0.95 && at.reuse_rough_spec == own.reuse_rough_spec &&
             abs(dot(at.surface - s.surface, s.normal)) < 0.003 * s.distance + 0.1;
  return b;
}

// How the pair's one ray counts at both its pixels. Each of the two is the one it is drawn for in half the frames, so each
// has two kinds of rays: drawn by its own density and by the other's. Both kinds are weighed by the mean of the two
// densities (Veach's balance heuristic), so that a direction which one of the pixels hardly ever draws, and the other
// has great use for, counts for no more than twice what a ray of its own had. (Weighed by the density it was drawn by
// alone, such a ray came to ten times that and more.)
// `drawn`: the density `direction` was drawn by, at `s`. Gives the factor of the first pixel's own weights; `falls` and
// `gleams` are the other's, for its diffuse and its reflected light.
float WeighPair(Beside b, float3 direction, float drawn, out float falls, out float gleams) {
  falls = gleams = 0;
  float other = 0;
  const float3 normal = b.at.normal;
  const float nol = dot(normal, direction);
  if (nol > 1e-4) {
    float cosine = nol / kPi, gleam = 0;
    other = cosine;
    if (b.at.reuse_rough_spec) {
      const float3 to_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - b.at.surface);
      const float nov = max(1e-5, abs(dot(normal, to_camera)));
      float3 t, u;
      Basis(normal, t, u);
      other = RoughDensity(RoughLobesOf(b.at.roughness, b.at.f0, nov), float3(dot(to_camera, t), dot(to_camera, u), nov),
                           float3(dot(direction, t), dot(direction, u), nol), cosine, gleam);
    }
    falls = 2 * cosine / (drawn + other);
    gleams = 2 * gleam / (drawn + other);
  }
  return 2 * drawn / (drawn + other);
}

// The light of the pair's ray at its other pixel, by WeighPair's weights. The ray left `s` from `origin`.
void LightBeside(Beside b, SurfaceRays s, float3 origin, float3 diffuse, float falls, float3 mirrored, float gleams,
                 bool to_sky, float first_t, uint2 rect_size) {
  const float3 light = diffuse * falls;
  EnvironmentIrradianceB[PixelOf(b.at.id)] = ShownDiffuse(light * pre_exposure);
  if (!b.at.need_spec) {
    const bool rough = b.at.reuse_rough_spec;
    KeepReflection(b.at.id, rect_size, to_sky ? 0 : mirrored * gleams, rough && to_sky ? gleams : -1,
                   rough ? first_t : -1);
  }
  if (LampsLiftedHere()) KeepAddedStart(b.at.id, rect_size, origin - s.surface, light);
}
#endif

#if CUT_SCENERY
// One rough ray per pixel before RR has a history. Give a set of four lanes four different
// 16 x 16 quadrants of a 32 x 32 tile. Pick a different offset in the corresponding
// 8 x 8 block of each quadrant. An odd multiplier permutes all 64 offsets.
// Keep partial tiles in their original order. Their lanes are too close to exchange rays.
uint2 CutPixel(uint2 id, uint2 rect_size, uint frame) {
  const uint2 cell = id % 32u, tile = id - cell;
  if (any(tile + 32u > rect_size)) return id;
  const uint quarter = cell.x % 4u;
  const uint rank = cell.x / 4u + 8u * cell.y;
  const uint seed = Hash(tile.x ^ (tile.y << 16) ^ Hash(frame * 17u + quarter + 4u * (rank / 64u)));
  const uint pick = (rank * (seed | 1u) + (seed >> 16)) % 64u;
  const uint2 block = uint2((rank >> 6) & 1u, rank >> 7) * 8u;
  return tile + uint2(quarter % 2u, quarter / 2u) * 16u + block + uint2(pick % 8u, pick / 8u);
}

// Exchange directions only where they see the same distant light to a first approximation.
// For two proposal densities p and q, let a quarter of min(p,q) come from the other pixel.
// Retain the rest of each proposal here. A ray sampled by p therefore contributes to q's
// integral with weight 1/(4*max(p,q)) times q's BRDF and cosine. Evaluate the BRDF at the
// receiving pixel. An unmatched lane keeps all its weight. The diffuse estimate never changes.
void CutReflection(SceneryPixel own, SurfaceRays s, float3 direction, float diff_weight, float spec_weight,
                   float3 mirrored, inout float3 reflected, inout float first_t) {
  const uint lane = WaveGetLaneIndex();
  const uint4 ballot = WaveActiveBallot(true);
  const uint2 half_wave = lane < 64u ? ballot.xy : ballot.zw;
  const uint live = (lane & 32u) == 0 ? half_wave.x : half_wave.y;
  const float3 eye = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  const float3 v = float3(dot(eye, s.tangent), dot(eye, s.bitangent), max(1e-5, abs(dot(eye, s.normal))));
  const RoughLobes lobes = RoughLobesOf(own.roughness, own.f0, v.z);
  const float own_pdf = max(1e-7, dot(s.normal, direction) / (kPi * diff_weight));
  float retained = 1, distance_sum = 0, hit_weight = 0;
  float3 shine = 0;
  [loop] for (uint i = 1; i < 4u; ++i) {
    // A read from an inactive lane is undefined, even at an edge or in a sparse wave.
    const bool present = (live & (1u << ((lane ^ i) & 31u))) != 0;
    const uint other = present ? (lane ^ i) : lane;
    const float3 separation = WaveReadLaneAt(s.surface, other) - s.surface;
    const float3 dir = WaveReadLaneAt(direction, other);
    const float t = WaveReadLaneAt(first_t, other);
    const float3 normal = WaveReadLaneAt(s.normal, other);
    const float roughness = WaveReadLaneAt(own.roughness, other);
    const uint2 offset = uint2(abs(int2(own.id) - int2(WaveReadLaneAt(own.id, other))));
    const float raise = WaveReadLaneAt(own.raise, other);
    const bool matches = present && any(offset >= 9u) && all(offset <= 23u) && dot(s.normal, normal) > 0.95 &&
                         abs(dot(s.geometric, separation)) < 0.0015 * s.distance + 0.1 &&
                         abs(own.roughness - roughness) < 0.12 && max(own.raise, raise) <= 2 * min(own.raise, raise);
    const bool plane = WaveReadLaneAt(matches ? 1u : 0u, other) != 0;
    const float spec = WaveReadLaneAt(spec_weight, other);
    const float p = WaveReadLaneAt(own_pdf, other);
    const float3 l = float3(dot(dir, s.tangent), dot(dir, s.bitangent), dot(dir, s.normal));
    float cosine, gleam = 0, q = 0;
    // Each pixel must lie on the other's plane. A hit must be distant enough that shifting
    // the ray origin changes the direction to the hit by less than ten degrees.
    if (matches && plane && spec > 0 && l.z > 1e-4 && dot(s.geometric, dir) > 0 &&
        (t < 0 || t > 6 * length(separation)))
      q = RoughDensity(lobes, v, l, cosine, gleam);
    const float inv = 0.25 / max(p, q);
    retained -= WaveReadLaneAt(inv * q, other);
    shine += WaveReadLaneAt(mirrored, other) * (gleam * inv);
    if (t >= 0) {
      hit_weight += gleam * inv;
      distance_sum += gleam * inv * t;
    }
  }
  reflected = reflected * retained + shine;
  if (first_t >= 0) {
    hit_weight += retained * spec_weight;
    distance_sum += retained * spec_weight * first_t;
  }
  if (hit_weight > 0) first_t = distance_sum / hit_weight;
}
#endif

// The diffuse light of the scenery's pixel `own`, whose rays start at `s`, and the reflection of a rough surface by the
// same ray; with them those of the pixel beside it, where that shares it.
void LightScenery(SceneryPixel own, SurfaceRays s, Beside beside, uint2 rect_size, uint frame) {
  const uint2 id = own.id, pixel = PixelOf(id);
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const float3 sky = BounceSky();
  const float diff_em_cap = emissive_on ? 8.0 : 0.0;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  DayShow(own.raise);
  float diff_first_t = -1.0;
  bool start_checked;
  float3 ray_origin = OpenRayOrigin(s, start_checked);
  // The ray's weights in the two lights it serves (RoughRay): 1 and none for a cosine ray of the diffuse light alone.
  float diff_weight = 1.0, spec_weight = 0.0;
  // Rays a pixel (RecordPathIndirect's bits 1-3, by the quality: docs/plan.md, "Steady noise"): Ray Reconstruction
  // settles a cut's light as fast as its input's noise lets it, so the diffuse light is a mean of that many rays,
  // this the first of them. Rough dielectrics use a mixture for the two lobes (RoughRay).
#if CUT_SCENERY
  const uint rays = 1u;  // Only the single-ray preset uses this shader. Keep the multi-ray loop out.
#else
  const uint rays = PAIRS ? 1u : 1u + ((rays_and_frame >> 1) & 7u);
#endif
  const bool rough = own.reuse_rough_spec && (samples_pitch & 2048u) == 0;
  // When the sky is over three stops above white, a few distant hits can carry
  // most of the light. Only use the distribution on broad, jointly sampled lobes.
  // Keep diagnostic pairs, cut-frame weights and test pictures on their own PDFs.
  uint daylight_at = 0;
  uint4 hints = 0;
#if !PAIRS && !CUT_SCENERY
  if (rough && own.roughness >= 0.45 && BounceCacheOn() && Picture() == 0 &&
      Luminance(sky) * pre_exposure > 8 && all(id < kDaylightSide * 32u)) {
    const uint2 cell = id >> 5;
    daylight_at = kDaylightAt + (cell.x + cell.y * kDaylightSide) * kDaylightStride;
    hints = State.Load4(daylight_at);
  }
#endif
  float3 direction;
  if (rough) {
    direction = RoughRay(s, id, frame, own.roughness, own.f0, hints, diff_weight, spec_weight);
  } else {
    const uint h = ScenerySeed(id, frame, 0u);
    direction = rays > 1u ? SectorRay(s, pixel, frame, 0u, rays)
                          : RayDirectionOf(s, ScenerySample(id, frame, h, Hash(h)));
    spec_weight = 1.0;  // (tests' bit 2048: the cosine ray's light unweighted, as until stage 7 item 5)
  }
#if PAIRS
  float falls = 0, gleams = 0;
  if (beside.shares) {
    const float mine = WeighPair(beside, direction, max(dot(direction, s.normal), 1e-4) / (kPi * diff_weight), falls, gleams);
    if (rough && !(spec_weight > 0)) gleams = 0;  // (under the surface's own shape)
    diff_weight *= mine;
    spec_weight *= mine;
  }
#endif
  const uint picture = Picture();
  if (picture == 3u) direction = to_sun;
  if (picture == 9u) {
    ray_origin = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    direction = normalize(s.surface - ray_origin);
    start_checked = true;
  }
  // A ray that ended just over the surface: traced again from over what the camera sees through there, if anything
  // (probes_common.hlsli, SeenThroughOrigin).
  float3 ray_rad = 0;
  [loop] for (uint attempt = 0u; attempt < 2u; ++attempt) {
    ray_rad = GatherRaySharcFast(ray_origin, direction, sky, state, diff_first_t, trace_mask, true, diff_em_cap, false);
    float3 open_origin;
    if (attempt != 0u || start_checked || !SeenThroughSuspect(s, ray_origin, direction, diff_first_t) ||
        !SeenThroughOrigin(s, open_origin))
      break;
    ray_origin = open_origin;
  }
  if (daylight_at) RecordDaylight(daylight_at, direction, diff_first_t, ray_rad);
  float3 diff_rad = ray_rad * diff_weight;
  float3 ends = RayEnd(diff_first_t);
  if (picture == 4u && !(ends.x + ends.y > 0)) diff_rad = 0;
  const bool first_dynamic = g_first_dynamic;  // (the further rays below set it again)
  const bool health_pixel = (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);  // (a 4x4 stride)
  // RoughRay already draws every sample from both lobes. Use each for the broad reflection as well.
  // As in GlossySample, the sky keeps its fractional weight and only hits contribute a distance.
  const bool all_rough = rough && rays > 1u && (SquareTest(probe_flags >> kCaptureTestsShift, pixel) & 8u) == 0;
  const bool to_sky = sky_to_composite && diff_first_t < 0.0;
  // (What it mirrors is seen through the game's mist, as in GlossySample; the diffuse light keeps the game's own.)
  const float3 mirrored =
      rough && !to_sky ? ThroughMist(ray_origin, direction, MistWay(diff_first_t, 0), ray_rad, state) : ray_rad;
  float3 reflected = to_sky ? 0 : mirrored * spec_weight;
  float sky_w = to_sky ? spec_weight : 0;
  float hit_w = diff_first_t >= 0 ? spec_weight : 0;
  float hit_sum = hit_w * diff_first_t;
#if CUT_SCENERY
  // CutReflection may change the reflected hit distance. Classify the original diffuse ray first.
  const bool distant = diff_first_t < 0 || diff_first_t > kFarEnd;
  if (rough && !first_dynamic && (SquareTest(probe_flags >> kCaptureTestsShift, pixel) & 1u) == 0 &&
      WaveGetLaneCount() >= 4u)
    CutReflection(own, s, direction, diff_weight, spec_weight, mirrored, reflected, diff_first_t);
  if (rough && BroadLobe(own.roughness) >= 1 && EyeAdjusted() > 1 &&
      (SquareTest(probe_flags >> kCaptureTestsShift, pixel) & 9u) == 0) {
    // Estimate nearby light with the original ray at full weight, distant light with all three.
    // A blocked extra direction contributes zero to the latter mean. It needs no surface lighting.
    float3 far_light = distant ? diff_rad : 0;
    [loop] for (uint j = 0; j < 2u; ++j) {
      const float3 d = SectorRay(s, pixel, frame, j, 2u);
      if (!FirstHopOpen(ray_origin, d, kFarEnd, trace_mask)) continue;
      float t;
      far_light += GatherRaySharcFast(ray_origin, d, sky, state, t, trace_mask, true, diff_em_cap, false);
    }
    diff_rad = (distant ? 0 : diff_rad) + far_light * (1.0 / 3.0);
  }
#endif
  if (rays > 1u) {  // the further rays, their diffuse light averaged with the first's
    [loop] for (uint r = 1u; r < rays; ++r) {
      float w = 1.0, sw = 0;
      float3 d = rough ? RoughRay(s, id, frame, own.roughness, own.f0, hints, w, sw, r)
                       : SectorRay(s, pixel, frame, r, rays);
      if (picture == 3u || picture == 9u) d = direction;
      float t;
      const float3 l = GatherRaySharcFast(ray_origin, d, sky, state, t, trace_mask, true, diff_em_cap, false);
      float3 v = l * w;
      const float3 end = RayEnd(t);
      ends += end;
      if (picture == 4u && !(end.x + end.y > 0)) v = 0;
      diff_rad += v;
      if (all_rough) {
        if (sky_to_composite && t < 0) sky_w += sw;
        else reflected += ThroughMist(ray_origin, d, MistWay(t, 0), l, state) * sw;
        if (t >= 0) {
          hit_w += sw;
          hit_sum += sw * t;
        }
      }
    }
    diff_rad /= float(rays);
  }
#if PAIRS
  if (beside.shares)
    LightBeside(beside, s, ray_origin, ray_rad, falls, mirrored, gleams, to_sky, diff_first_t, rect_size);
#endif

  float3 irradiance = diff_rad;
  // The cache's health (probes_common.hlsli): our light at the pixels of a 4x4 stride.
  if (health_pixel && own.kind == 0u && !first_dynamic && pre_exposure > 0.0) {
    const float ours = Luminance(irradiance);
    HealthCount(kHealthPixels, true);
    HealthCount(kHealthPixelsBright, ours * pre_exposure > 16);
    HealthMost(kHealthPixelMost, ours);
    HealthMost(kHealthPreExposure, pre_exposure);
    HealthSum(kHealthPixelSum, ours);
  }
  if (picture == 2u || picture == 3u)  // (half the picture's white where every ray does it)
    irradiance = ends * (0.5 / (rays * pre_exposure));
  if (picture == 9u) irradiance = ray_rad / max(kNeutralAlbedo, 0.01);
  if (picture == 10u || picture == 12u) irradiance = picture == 10u ? 300.0 : 0.0;
  if (picture == 8u) {
    float3 cell, glow;
    irradiance = BounceLight(s.over, s.geometric, state, cell, glow) ? cell : 0;
  }
  EnvironmentIrradianceB[pixel] = picture > 1u ? float4(min(irradiance * pre_exposure, 60000.0), kOurs)
                                               : ShownDiffuse(irradiance * pre_exposure);
  if (LampsLiftedHere()) KeepAddedStart(id, rect_size, ray_origin - s.surface, irradiance);

  if (!own.need_spec) {
    if (own.reuse_rough_spec) {
      const float scale = all_rough ? rcp(float(rays)) : 1.0;
      const float hit = all_rough ? (hit_w > 0.0 ? hit_sum / hit_w : -1) : diff_first_t;
      KeepReflection(id, rect_size, reflected * scale, sky_w > 0.0 ? sky_w * scale : -1, hit);
    } else KeepReflection(id, rect_size, 0, -1, -1);
  }
}

// First pass. Trace diffuse light on scenery, then queue glossy and
// character samples. The two follow-up passes can run concurrently.
[numthreads(8, 8, 1)] void PathIndirectBase(uint3 tid : SV_DispatchThreadID) {
  const bool worked = ProbesWork();
  const uint frame = rays_and_frame >> 16;
  if (tid.x == 0 && tid.y == 0) {
    // (Bit 1: a test's picture, no reflections. From bit 8 on: the glossy tier, and 1.)
    Out.Store(4u, worked ? (Picture() > 1u ? 3u : 1u) | ((GlossyTier() + 1u) << 8) : 0u);
    // The glossy parts' motion counts start at 0 with the frame's mark, as reflections.hlsl's Begin leaves them (its
    // kMotionAt, 36 words from byte 144): ReflectHold counts into them at the composite.
    [unroll] for (uint m = 0; m < 8u; ++m) Out.Store4(144u + m * 16u, uint4(0u, 0u, 0u, 0u));
    Out.Store4(272u, uint4(0u, 0u, 0u, 0x10000u | frame));
  }
  if (!worked) return;

  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  // A film's comparison: the pairs on the even squares of the picture, a ray a pixel on the odd ones.
  if ((rays_and_frame & 0x8000u) != 0 &&
      TestSquare(uint2(PAIRS ? tid.x * 2u : tid.x, tid.y) / kPairBlock * kPairBlock, rect_size) != (PAIRS ? 0u : 1u))
    return;
  Beside beside = (Beside)0;
#if PAIRS
  // Where both pixels take a ray and lie on one surface the first one's does for both. Else each has its own.
  uint2 first_id, second_id;
  PairAt(tid.xy, frame, first_id, second_id);
  SceneryPixel own = SceneryPixelAt(first_id, rect_size);
  SceneryPixel other = SceneryPixelAt(second_id, rect_size);
  const bool both = own.ray && other.ray;
  if (!own.ray) {
    const SceneryPixel first = own;
    own = other;
    other = first;
  }
  [loop] for (uint turn = 0u; turn < 2u && own.ray; ++turn) {
    const uint2 pixel = PixelOf(own.id);
    const SurfaceRays s = SurfaceRaysAt(pixel, Depth.Load(int3(pixel, 0)), normal_bias, normal_scale);
    if (both && turn == 0u) beside = BesideOf(other, own, s);
    LightScenery(own, s, beside, rect_size, frame);
    if (!both || beside.shares) break;
    own = other;
  }
#else
#if CUT_SCENERY
  tid.xy = CutPixel(tid.xy, rect_size, frame);
#endif
  const SceneryPixel own = SceneryPixelAt(tid.xy, rect_size);
  if (!own.ray) return;
  const uint2 pixel = PixelOf(own.id);
  LightScenery(own, SurfaceRaysAt(pixel, Depth.Load(int3(pixel, 0)), normal_bias, normal_scale), beside, rect_size,
               frame);
#endif
}

#elif PATH_INDIRECT_SPEC

// Pass 2a of Software-SER PathIndirect: ALL compacted glossy & metallic reflections (environment floors, brass pillars,
// mirrors, AND character weapons/armor). Evaluates exact GGX VNDF + GgxSampleWeight with fresh per-pixel SunSeen +
// unbiased RIS-16 LampsOverPiStochastic + rock-steady converged DDGI (zero SHaRC voxel pulsing on floors or Cloud's
// sword, full direct light on reflected dynamic props!) + 2nd-bounce metallic continuation + exact fractional sky
// cubemap handoff to Composite.
[numthreads(64, 1, 1)] void PathIndirectSpec(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
  const uint count = min(WorkBuf.Load(kPixelListCountAt), n_pixels);
  if (idx >= count) return;

  const uint packed = WorkBuf.Load(kPixelListAt + idx * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const bool is_char = (packed & 0x40000000u) != 0u;
  const bool is_metal = (packed >> 31) != 0u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = kSpecListOffset + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = kSpecListOffset + n_pixels * kSpecHitOffset + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 ga = GBufferA.Load(int3(pixel, 0));
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float metallic = GameMetallic(gb.r, model);
  const float roughness = max(0.04, GameRoughness(gb.b, model));
  const float alpha = max(roughness * roughness, 1e-4);
  const float f0 = GameF0(ga.a, metallic, model, 0.7).x;

  const uint frame = rays_and_frame >> 16;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint emissive_code = (rays_and_frame >> 8) & 31u;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  const float nov = max(1e-5, abs(dot(s.normal, v)));
  const float emissive_cap = PathEmissiveCap(emissive_on, model, emissive_code, alpha, is_char);
  const bool polished = metallic >= 0.20 || roughness < 0.35;
  const uint s_rays = (is_char && polished ? 2u : 1u) * (HighGloss() && polished ? 2u : 1u);
  const uint old_squares = (samples_pitch >> 23) & 3u;
  const bool static_only = (old_squares & (1u << TestSquare(id, rect_size))) != 0;

  float hit;
  const float4 glossy = GlossySample(s, KeptRaise(p_idx), pixel, frame, v, nov, f0, roughness, alpha, trace_mask, s_rays,
                                     emissive_cap, sky_to_composite, static_only, (samples_pitch & 2048u) != 0, hit);
  float3 rad = glossy.rgb;
  // The lamps' light beside their own, as it gleams here (a ray whenever it is a hundredth of the picture's white). What
  // it does to the surface's own colour is PathAdded's, and PathIndirectChar's.
  if (LampsLiftedHere()) {
    const float white = 1.0 / max(pre_exposure, 1e-9);
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x3C91u)));
    float3 gleam;
    AddedHere(s.surface, s.normal, SafeRayOrigin(s), trace_mask, 0.01 * white, 0.125, is_char ? kPeopleMost * white : 0.0,
              ShineOf(s.normal, v, roughness, f0, 0), GgxMeanWeight(f0, roughness, nov), state, gleam);
    rad += gleam;
  }
  const float w_out = glossy.w;
  const uint2 sample = uint2(f32tof16(min(rad.r, 60000.0)) | (f32tof16(min(rad.g, 60000.0)) << 16),
                             f32tof16(min(rad.b, 60000.0)) | (f32tof16(w_out) << 16));
  Out.Store2(frame_at, sample);
  // A character's glossy part, for the hold at the composite (reflections.hlsl, ReflectHold: while the part moves on
  // its own its reflection is the mean of its neighbours' over the last frames): the hit distance's sign marks it (the
  // resolve takes it off), and its sample is kept a second time where that pass's neighbours read it (TracedAt
  // there). Not the eyes: a mean over a patch and a quarter second is no catchlight.
  const bool held = is_char && model != kGameEye;
  if (held) Out.Store2(kSpecListOffset + n_pixels * 12u + p_idx * 8u, sample);
  Out.Store(hit_at, asuint(hit) | (held ? 0x80000000u : 0u));
  // (A metal has no diffuse colour to speak of: no rays for that light.)
  if (is_metal) EnvironmentIrradianceB[pixel] = ShownDiffuse(0);
}

#elif PATH_INDIRECT_CHAR

#ifndef BRIGHT_BOOST
#define BRIGHT_BOOST 2
#endif
static const uint kBrightBoost = BRIGHT_BOOST;  // a power of two: white cloth's rays, in Quality too
#include "lighting/far_light.hlsli"
#include "indirect/hair_visibility.hlsli"
#if PRIME_PIXELS
#include "indirect/prime_moving.hlsli"
#endif

// Find a definite blocker beyond the hair before walking all the masked
// triangles near the head. A static surface beyond the probe radius but
// in front of the blocker would take the far lookup. Keep the full test
// whenever such a surface might intervene, including masked geometry.
bool ClosedBeyondHair(float3 origin, float3 direction) {
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = direction;
  ray.TMin = kOwnHair;
  ray.TMax = min(kMovingReach, max_distance);
  if (ray.TMax <= kCharReach) return false;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> wall;
  wall.TraceRayInline(Scene, kAsDrawn, kDynamic, ray);
  wall.Proceed();
  if (wall.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return false;
  const float t = wall.CommittedRayT();
  if (t <= kCharReach) return true;
  ray.TMin = kCharReach;
  ray.TMax = t;
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> level;
  level.TraceRayInline(Scene, kAsDrawn, kStatic, ray);
  level.Proceed();
  return level.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// Character diffuse with a 100 cm static lookup and an 8 m moving-wall test.
// Glossy and metallic materials have a separate specular sample in PathIndirectSpec.
[numthreads(64, 1, 1)] void PathIndirectChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint index = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
#if PRIME_PIXELS
  if (!PrimeMoving()) return;
  // One of each pair in the compacted list. Use the very same first direction, mask and cell jitter as below.
  const uint idx = index * 2u + (Hash(index ^ Hash(rays_and_frame >> 16)) & 1u);
#else
  const uint idx = index;
#endif
  const uint2 counts = WorkBuf.Load2(kPixelListCountAt + 4u);
  if (idx >= min(counts.x + counts.y, n_pixels)) return;
  const uint slot = idx < counts.x ? idx : n_pixels - 1u - (idx - counts.x);
  const uint packed = WorkBuf.Load(kPixelListAt + (n_pixels + slot) * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const bool has_spec = (packed & 0x40000000u) != 0u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = kSpecListOffset + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = kSpecListOffset + n_pixels * kSpecHitOffset + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = CharacterRays(SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale), pixel, normal_bias,
                                      normal_scale);
  const float material = GBufferB.Load(int3(pixel, 0)).a;
  const uint model = uint(round(material * 255.0)) & 15u;
  const bool body = BodyPixel(int2(pixel), model);
  const float own_hair = HairOrFur(model, body) ? kOwnHair : 0.0;

  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  DayShow(KeptRaise(p_idx));
  const float3 sky = BounceSky();
  const float3 ray_origin = SafeRayOrigin(s);

  // The game's subsurface filter blurs noise into patches before RR sees
  // it. Double the rays for skin and eyes, and for all in the two frames
  // after a camera cut, before RR has a history. Four times as many for
  // white cloth, whose grain RR's older models leave standing. Tests:
  // pt_debug 16, eight rays and more.
  const uint test_bits = samples_pitch & 0xFFFFu;
  const bool subsurface = FineDiffuse(model);
  const bool warming = (samples_pitch & 0x8000000u) != 0;
  const uint boost = subsurface ? (samples_pitch >> 16) & 3u : 0u;
  const uint more = subsurface ? min(1u, boost) : BrightPixel(int2(pixel)) ? kBrightBoost - min(1u, quality >> 1) : 0u;
  const uint normal = quality >= 2u ? 2u : 1u;
  // On the cabin wall a few directions see most of the light. While the lamp moves, use at least
  // four directions from the same net as white cloth. The samples still carry the full light.
  // Performance hair used one open/blocked test. Average four such tests against
  // the same distant lobe. Moving the probe towards the open subset instead made
  // hair brighter as the sample count increased (lighting-tests.md, Kalm).
  const bool strands = model == kGameHair && own_hair > 0 && quality < 2u;
  const uint least = strands || (packed & 0x80000000u) != 0 ? 4u : 1u;
  const uint d_rays = max(least,
      (test_bits & 16u) != 0 ? 8u << boost : normal << max(more, min(1u, more) + (warming ? 1u : 0u)));
  const bool net = !strands && (test_bits & 256u) == 0;
  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  const float diff_em_cap = emissive_on ? 5.0 : 0.0;
  // A moving interior can enclose the whole view and still be absent from the probes. Look across
  // the cabin for its walls before handing an open direction to the static field at one metre.
  // Tests: pt_debug 1 and 8 keep the old reach on even and odd squares respectively, 9 everywhere.
  const uint short_reach = (test_bits & 1u) | ((test_bits >> 2) & 2u);
  const bool old = (short_reach & (1u << TestSquare(id, rect_size))) != 0;
  const float dynamic_reach = !old && (trace_mask & kDynamic) != 0 ? kMovingReach : 0.0;
#if PRIME_PIXELS
  const float3 direction = net ? RayDirectionNet(s, pixel, frame, 0u, firstbithigh(d_rays))
                               : RayDirectionStratified(s, pixel, frame, 0u, d_rays);
  GatherRaySharcFast(ray_origin, direction, sky, state, diff_first_t, trace_mask, true, diff_em_cap,
                     false, kCharReach, dynamic_reach, body, true, own_hair);
#else
  const bool omit_moving = (samples_pitch & 0x2000000u) != 0 && TestSquare(id, rect_size) == 0;
  float4 known = 0;
  float3 unlearned = 0;
  // Hair's reflection too, off its lobe over strands thinner than a pixel: of dark hair's ambient light it is more than
  // half, and the game's would be the one light on it that is not ours.
  const bool mirrors = !has_spec && model != 0u;
  // The light where the open rays end, for all of them at once (far_light.hlsli). Tests: pt_debug 16777216 has each
  // look for itself, as before.
  bool at_once = d_rays <= 32u && (samples_pitch & 0x10000000u) == 0;
  OpenWays ways = NoWays(d_rays);
  FarLight far_light = (FarLight)0;
  const uint start = state;

  // In a moving interior, most rays can hit a wall in front of a bright
  // static probe. Keep eight ordinary extra tests until a guide is available.
  const bool enclosed = strands && at_once && d_rays == 4u && dynamic_reach > 0 && EyeEnclosed() < 0.25;
  const uint2 cell = id >> 6;
  const uint tile_index = cell.x + cell.y * kHairGuideSide;
  const uint guide_at = kHairGuideAt + tile_index * kHairGuideStride;
  const bool guide = enclosed && BounceCacheOn() && all(cell < kHairGuideSide);
  uint4 prefix = 0;
  if (guide) prefix = State.Load4(guide_at);
  const uint guided = prefix.w ? 4u : 0u;
  // Keep the first two full rays on the original distribution. Only
  // those rays train the next frame's maps when both guides are ready.
  const uint light_at = kHairLightAt + tile_index * kHairLightStride;
  uint light_total = 0;
  if (guided) light_total = HairLightTotal(light_at);
  const uint aimed = light_total ? 2u : 0u;
  // Each occupied cell spans 4 pi / 512 steradians. N * pi * q for multiple
  // importance sampling with four weighted full rays and N guided tests.
  const float scaled_density = guided * 128.0 / max(1u, prefix.w);
  float visibility = 0;
  [loop] for (uint look = 0u; look < 2u; ++look) {
    [loop] for (uint r = 0u; r < d_rays; ++r) {
      float first_t = -1.0;
      const bool aim = at_once && r >= d_rays - aimed;
      uint bin = 0;
      float3 direction;
      [branch] if (aim) {
        direction = HairLightRay(light_at, light_total, start, r - (d_rays - aimed), aimed, bin);
        if (dot(direction, s.geometric) <= 0 || HairCosine(s, direction) <= 0) continue;
      } else {
        direction = net ? RayDirectionNet(s, pixel, frame, r, firstbithigh(d_rays))
                        : RayDirectionStratified(s, pixel, frame, r, d_rays);
      }
      const float3 rad = GatherRaySharcFast(ray_origin, direction, sky, state, first_t, trace_mask, true, diff_em_cap,
                                            false, kCharReach, dynamic_reach, body, at_once, own_hair);
      float weight = 1;
      if (guide && at_once) {
        if (!aim) {
          bin = HairBin(direction);
          RecordHairLight(light_at, bin, rad);
        }
        if (aimed) weight = HairLightWeight(light_at, light_total, aimed, bin, HairCosine(s, direction));
      }
      AddWay(ways, r, direction);
      if (guide && at_once && g_first_open)
        visibility += weight * HairOpening(guide_at, s, direction, scaled_density, !aim);
      if (!omit_moving || !g_first_dynamic) diff_rad += weight * rad;
      if (!omit_moving && g_first_dynamic) {
        if (g_first_learned)
          known += weight * float4(g_first_material, 1);
        else
          unlearned += weight * g_first_material;
      }
      if (r == 0u) diff_first_t = first_t;
    }
    // After weighting, the full rays still represent four cosine samples
    // for the far probe. Its extra checks use the separate map of openings.
    if (enclosed && at_once) {
      const uint extra = guided ? guided : 8u;
      [loop] for (uint v = 0u; v < extra; ++v) {
        float3 d;
        [branch] if (guided) d = HairGuideRay(guide_at, prefix, start, v, extra);
        else d = RayDirectionStratified(s, pixel, frame ^ 0x5d283f97u, v, extra);
        const float p = HairCosine(s, d);
        if (guided && (dot(d, s.geometric) <= 0 || p <= 0)) continue;
        if (ClosedBeyondHair(ray_origin, d)) continue;
        uint visibility_state = Hash(start ^ Hash(v + 0x83ab129du));
        float unused_t;
        GatherRaySharcFast(ray_origin, d, sky, visibility_state, unused_t, trace_mask, true, 0,
                           false, kCharReach, dynamic_reach, body, true, own_hair, true);
        AddWay(ways, d_rays + v, d);
        if (guided && g_first_open) visibility += p / (4 * p + scaled_density);
      }
      ways.rays += extra;
    }
    if (!guided) visibility = float(countbits(ways.open)) / ways.rays;
    if (!at_once || ways.open == 0u || FarLightAt(s, ray_origin, kCharReach, ways, far_light, strands)) break;
    // No probe there knows it yet: the rays once more, each on to what it meets.
    at_once = false;
    state = start;
    diff_rad = unlearned = 0;
    known = 0;
  }
  const float inv_d = 1.0 / float(d_rays);
  // New sections have no colour until the next frame's finalize. Estimate their reflectance
  // from the other moving surfaces seen by this pixel's rays, keeping their own incident light.
  // A pixel can miss every learned section. Only share samples within a small screen tile:
  // after compaction two lanes in the same wave can be on opposite sides of the screen.
  const uint tile = (id.x >> 4) | ((id.y >> 4) << 16);
  if (WaveActiveAnyTrue(known.w == 0 && any(unlearned > 0)) && WaveActiveAllEqual(tile)) {
    const float4 nearby = WaveActiveSum(known);
    if (known.w == 0) known = nearby;
  }
  const float3 estimate = known.w > 0 ? known.rgb / known.w : kNeutralAlbedo;
  if (known.w > 0) diff_rad = max(0, diff_rad + (estimate - kNeutralAlbedo) * unlearned);
  diff_rad *= inv_d;
  // The lamps' light beside their own. (More of its rays than on the scenery: the game blurs a skin's light, and what
  // is left of a few bright pixels is patches.)
  // What stands near by the rays, the rest at once: what of it falls on the surface, and what that mirrors.
  float3 mirrored = diff_rad;
  if (LampsLiftedHere()) {
    const float ours = AddedAgainst(diff_rad);
    const bool gleams = mirrors && model != kGameHair;
    Shine shine = NoShine();
    float mean_weight = 1;
    if (gleams) {
      const float4 gb = GBufferB.Load(int3(pixel, 0));
      const float roughness = max(0.04, GameRoughness(gb.b, model));
      shine = ShineOf(s.normal, normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface), roughness,
                      GameF0(GBufferA.Load(int3(pixel, 0)).a, GameMetallic(gb.r, model), model, 0.7).x, kMattHere);
      mean_weight = GgxMeanWeight(shine.f0, roughness, shine.nov);
    }
    float3 gleam;
    const float3 added = AddedHere(s.surface, s.normal, ray_origin, trace_mask, 0.25 * shine.matt * ours, 0.125,
                                   kPeopleMost / max(pre_exposure, 1e-9), shine, mean_weight, state, gleam);
    diff_rad += added;
    mirrored += gleams ? gleam : added;  // (hair's reflection is off its lobe: strands thinner than a pixel)
  }
  if (at_once && ways.open != 0u) {
    float3 far, far_mirrored;
    FarLightOn(s, pixel, frame, net, far_light, ways, mirrors, model, far, far_mirrored, strands ? visibility : -1.0);
    diff_rad += far;
    mirrored += far_mirrored;
  }
  if ((test_bits & 2u) != 0) diff_rad = 0;
  EnvironmentIrradianceB[pixel] = ShownDiffuse(diff_rad * pre_exposure);

  if (!has_spec) {
    if (mirrors) {
      Out.Store2(frame_at, uint2(f32tof16(min(mirrored.r, 60000.0)) | (f32tof16(min(mirrored.g, 60000.0)) << 16),
                                 f32tof16(min(mirrored.b, 60000.0)) | (f32tof16(1.0) << 16)));
      Out.Store(hit_at, asuint(diff_first_t >= 0.0 && model != kGameHair ? diff_first_t : 65504.0));
    } else {
      Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
      Out.Store(hit_at, asuint(65504.0));
    }
  }
#endif
}

#elif PATH_ADDED

// Pass 3: the lamps' light beside their own at each pixel that the base pass left a start for (AddedStartAt), in a pass
// of its own, where a ray that the roulette skips saves its share of the rays' cost (in the base pass a ray cost its
// wave's slowest lane: a roulette there saved nothing). The ray is traced always where that light is kAddedFull of
// ours at the pixel (AddedAgainst), else as seldom as it is less, kAddedLeast of the times at the least.
static const float kAddedFull = 0.5, kAddedLeast = 1.0 / 16;

[numthreads(8, 8, 1)] void PathAdded(uint3 thread : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 id = thread.xy;
  if (id.x >= rect_size.x || id.y >= rect_size.y || !ProbesWork()) return;  // (the base pass left no starts then)
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint2 start = WorkBuf.Load2(AddedStartAt(n_pixels, id.y * rect_size.x + id.x));
  if ((start.y >> 31) == 0) return;
  const uint frame = rays_and_frame >> 16;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  // The pixel's point and shading normal (SurfaceRaysAt's), its rays' start and our light there (the base pass's).
  const float3 surface = SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0)));
  const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
  const float3 normal = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), normalize(to_camera));
  const float3 origin = surface + float3(f16tof32(start.x), f16tof32(start.x >> 16), f16tof32(start.y));
  const float ours = f16tof32((start.y >> 16) & 0x7FFFu);

  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x61C8u)));
  // What reflects the light its diffuse rays find has the lamp's gleam by the same ray, into the record the base pass
  // left (KeepReflection). What is smoother has it of PathIndirectSpec.
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float metallic = GameMetallic(gb.r, model), roughness = max(0.04, GameRoughness(gb.b, model));
  const bool shines = TakesReflection(model) && !OwnReflection(model, metallic, roughness, GlossyTier());
  const float f0 = GameF0(GBufferA.Load(int3(pixel, 0)).a, metallic, model, 0.7).x;
  Shine shine = NoShine();
  if (shines) shine = ShineOf(normal, normalize(to_camera), roughness, f0, kMattHere);
  float3 gleam;
  const float3 comes = AddedHere(surface, normal, origin, trace_mask, kAddedFull * shine.matt * ours, kAddedLeast, 0.0,
                                 shine, GgxMeanWeight(f0, roughness, shine.nov), state, gleam);
  if (shines && any(gleam > 0)) {
    const uint at = kSpecListOffset + n_pixels * 4u + (id.y * rect_size.x + id.x) * 8u;
    const uint2 was = Out.Load2(at);
    const float3 both = min(float3(f16tof32(was.x), f16tof32(was.x >> 16), f16tof32(was.y)) + gleam, 60000.0);
    Out.Store2(at, uint2(f32tof16(both.r) | (f32tof16(both.g) << 16), f32tof16(both.b) | (was.y & 0xFFFF0000u)));
  }
  if (any(comes > 0)) {  // (into the base pass's: ShownDiffuse)
    const float4 was = EnvironmentIrradianceB[pixel];
    EnvironmentIrradianceB[pixel] = float4(min(was.rgb + comes * (pre_exposure * BouncedLevel()), 60000.0), was.a);
  }
}
#endif
