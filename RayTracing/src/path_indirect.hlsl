// Stage 7 Software-SER 3-pass PathIndirect (shared probes root signature; src/probes.cpp):
//   Pass 1 (PATH_INDIRECT_BASE): full-res 1-ray SHaRC environment diffuse + 2-queue warp compaction
//     ([0..n_pixels) glossy/metallic specular; [n_pixels..2*n_pixels) character diffuse).
//   Pass 2a (PATH_INDIRECT_SPEC): compacted glossy/metallic specular (exact GGX VNDF + direct sun/RIS lamps +
//     DDGI far-field + 2nd-bounce metallic continuation + fractional sky handoff to Composite).
//   Pass 2b (PATH_INDIRECT_CHAR): character diffuse (more rays on skin, rough-spec reuse).
//   Pass 3 (PATH_GLOW, R4): at each of the base pass's pixels a sample of the glow lights and one of the light that the
//     lamps have beside their own (lamp_light.hlsli), each one's ray kept by a roulette on its light against the
//     bake's (beside 2a and 2b: the pixels it writes are the base pass's alone).
// What they write is what the picture shows: our light with the artists' share under it (fill_light.hlsli).
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
#include "pixel_lists.hlsli"
#include "capture_tests.hlsli"
#include "game_surface.hlsli"
#include "ggx.hlsli"

// Independent RT presets share the indirect dispatch only while both effects are enabled.
bool JointRt() { return (rays_and_frame & 64u) != 0; }
bool HighGloss() { return (rays_and_frame & 128u) != 0; }
uint GlossyTier() { return JointRt() ? (HighGloss() ? 2u : 1u) : (rays_and_frame >> 4) & 3u; }

#include "glossy.hlsli"
// Whether the glow lights light the pixel `id` of the view (stage 7 item 6: their light in place of the glow a ray
// took off a glowing prop). Tests (the add-on's pt_debug 32, 32768): on one colour of squares only, the even ones
// (column and row adding up even) or the odd, the others as with GlowLights=0 (the glow a ray meets, capped); both
// bits, on none. The squares are reflections.hlsl's for the hold (kHeldSquares across the view), so a film holds both
// forms in every frame (tools/film.py --squares); the bounce cache's cells keep both.
static const uint kGlowSquares = 30;
// The colour of the pixel `id`'s square: 0 even, 1 odd.
uint GlowSquare(uint2 id, uint2 rect_size) {
  const uint2 square = id * kGlowSquares / rect_size.x;
  return (square.x ^ square.y) & 1u;
}
bool GlowLightsAt(uint2 id, uint2 rect_size) {
  if (glow_count == 0) return false;
  const uint which = ((samples_pitch >> 5) & 1u) | ((samples_pitch >> 14) & 2u);  // 1 even, 2 odd, 3 none
  if (which == 0u) return true;
  return which != 3u && GlowSquare(id, rect_size) == which - 1u;
}
// How many lamps a pixel weighs for the light that they have beside their own (lamps.hlsli, AddedLight), and its ray to
// the one it takes: traced as often as `most` times that light is of the game's own at the pixel (`bake`, nits; 0: none
// known), `least` of the times at the least, and what it brings then by so much more.
//   `held` (nits, by its strongest colour; 0: as it is): for this surface a lamp is no stronger than brings one that faces
// it so much. For people that is kPeopleMost of the picture's white. A room needs a fire as strong as it looks, and that
// burns out whoever is within 3 m of it: 65% of Cloud's skin at 1 m, none of it so (the saved inn, 2026-12-28).
static const uint kAddedPicks = 4;
static const float kPeopleMost = 0.8;
bool LampsLiftedHere() { return (probe_flags & kLampsLifted) != 0; }
float3 AddedHere(float3 surface, float3 normal, float3 origin, uint mask, float bake, float most, float least,
                 float held, inout uint state) {
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  uint lamp;
  float3 added;
  if (!AddedLight(surface, normal, pre, kAddedPicks, held, state, lamp, added)) return 0;
  const float keep = bake > 0.0 ? clamp(most * Luminance(added) / bake, least, 1.0) : 1.0;
  return Random(state) < keep && AddedSeen(lamp, origin, pre, mask, state) ? added / keep : 0;
}
#if !PATH_GLOW
// Each pixel's room (RoomRound), which the first pass keeps for those after it and for the composite's (reflections.hlsl,
// ReflectRrOut): a word a pixel, where the game form has its list of them.
void KeepRoom(uint idx, RoomAt room) { Out.Store(kSpecListOffset + idx * 4u, RoomWord(room)); }
RoomAt KeptRoom(uint idx) { return RoomOfWord(Out.Load(kSpecListOffset + idx * 4u)); }
#endif
// The game's light at a pixel (nits), 0 where it has none.
float BakeAt(float4 bake) {
  return GameBake(bake) && pre_exposure > 0.0 ? clamp(Luminance(max(bake.rgb, 0.0)) / pre_exposure, 1e-5, 60000.0) : 0.0;
}
// Whether the glow lights' samples at the pixel `id` take their light's box's way too (glow_lights.hlsli, GlowSample).
// Tests (the add-on's pt_debug 524288, 1048576, here samples_pitch's bits 21, 22): the cone alone on one colour of
// squares only, the even ones or the odd; both bits, everywhere.
bool GlowBoxAt(uint2 id, uint2 rect_size) {
  const uint which = (samples_pitch >> 21) & 3u;
  return which == 0u || (which != 3u && GlowSquare(id, rect_size) != which - 1u);
}

#if PATH_INDIRECT_SPEC
#include "path_trace.hlsli"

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
#define PAIRS 0  // 1: one ray for two pixels of scenery (ray tracing's Performance; docs/recon.md)
#endif

// The diffuse colour RoughRay takes a surface to have (the passes do not read the base colour), and the least and
// the most of the frames it gives the lobe.
#ifndef ROUGH_ALBEDO
#define ROUGH_ALBEDO 0.3
#endif
static const float kRoughLobeLeast = 0.1, kRoughLobeMost = 0.6;

// Each ray on a rough dielectric samples both its diffuse and its specular light. Choose from the GGX lobe's
// visible normals for a share of the rays (a reflection below the shading plane mirrored above it), otherwise
// sample the cosine distribution. The share estimates how much of the outgoing light is specular, using the
// composite's factor and a diffuse albedo of ROUGH_ALBEDO. This makes the combined weight nearly independent
// of direction. Each weight is its lobe's density over the mixture density, with spec_weight also divided by
// the mean weight of the specular lobe (GgxMeanWeight).
float3 RoughRay(SurfaceRays s, uint2 pixel, uint frame, float roughness, float f0, out float diff_weight,
                out float spec_weight, uint i = 0) {
  const uint h0 =
      Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(0xA0E1u + i))));
  const uint h1 = Hash(h0), h2 = Hash(h1);
  const float2 u = float2(h0 >> 8, h1 >> 8) * (1.0 / 16777216.0);
  const float3 to_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  const float nov = max(1e-5, abs(dot(s.normal, to_camera)));
  const float3 v = float3(dot(to_camera, s.tangent), dot(to_camera, s.bitangent), nov);
  const float alpha = max(roughness * roughness, 1e-4);
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  const float mean_weight = max(f0 * (e - bias) + bias, 1e-4);
  const float factor = saturate((1 + f0 * ((1 - e) / e)) * mean_weight);
  const float share = clamp(factor / (ROUGH_ALBEDO + factor), kRoughLobeLeast, kRoughLobeMost);
  float3 l;
  if (float(h2 >> 8) * (1.0 / 16777216.0) < share) {
    const float3 m = SampleGgxVndf(v, alpha, u);
    l = 2.0 * dot(v, m) * m - v;
    l.z = abs(l.z);
  } else {
    const float phi = 2 * kPi * u.x, r = sqrt(u.y);
    l = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1 - u.y)));
  }
  l.z = max(l.z, 1e-4);
  l = normalize(l);
  // The lobe's density at l: its own, and that of the reflection below the plane that mirrors onto l (a visible
  // normal gives it while the half vector of v and that reflection is above the plane).
  const float3 half_vector = normalize(v + l);
  float lobe = GgxVndfPdf(half_vector.z, nov, alpha);
  if (v.z > l.z) lobe += GgxVndfPdf(normalize(float3(v.xy + l.xy, v.z - l.z)).z, nov, alpha);
  const float cosine = l.z / kPi;
  const float density = share * lobe + (1 - share) * cosine;
  diff_weight = cosine / density;
  spec_weight = GgxBrdfCos(f0, alpha, nov, l.z, half_vector.z, dot(v, half_vector)).x / (density * mean_weight);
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

#if PAIRS
// What a ray that was drawn by the density `density` counts for in the reflection of a rough surface: RoughRay's
// `spec_weight`, for a ray that was drawn for the pixel beside it.
float RoughLobe(float3 normal, float3 surface, float3 direction, float roughness, float f0, float density) {
  const float3 to_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  const float nov = max(1e-5, abs(dot(normal, to_camera))), nol = dot(normal, direction);
  if (!(nol > 0)) return 0;
  const float alpha = max(roughness * roughness, 1e-4);
  float e, bias;
  GameDfgFit(roughness, nov, e, bias);
  const float3 half_vector = normalize(to_camera + direction);
  const float lobe =
      GgxBrdfCos(f0, alpha, nov, nol, saturate(dot(normal, half_vector)), saturate(dot(to_camera, half_vector))).x;
  // (No more than the least share of the frames gives a ray of its own.)
  return min(lobe / (density * max(f0 * (e - bias) + bias, 1e-4)), 1 / kRoughLobeLeast);
}
#endif

// Cosine sampling for two and four rays a pixel. Visit the same half (two rays)
// or quadrant of the azimuth/radius-squared square (four rays) at a time
// in a block. Each pixel still covers every cell and each marginal stratum
// once. Sharing an individual sample or a radial permutation across the
// block would leave grain that reinforces across pixels under reconstruction.
float3 SectorRay(SurfaceRays s, uint2 pixel, uint frame, uint i, uint n) {
  if (n != 4 && n != 2) return RayDirectionStratified(s, pixel, frame, i, n);
  const uint block = Hash((pixel.x >> 3) | ((pixel.y >> 2) << 16));
  const uint rot = Hash(block ^ Hash(frame ^ 0x726C7355u));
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
//   10, 11, 12  a light of 300 nits everywhere, the game's bake, no light: what puts the others in nits (12 is what
//      the picture has besides them, a dirty pane's haze; 9 over 8 is our scene's colour there)
//   13, 14  how much of the day our scene brings to the side the surface faces (DayBrings), and how bright the bake has
//      the place, from its brightest side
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
  RoomAt room;
};

// What the pixel `id` of the view takes, put into the lists of the passes after this one where they light it.
SceneryPixel SceneryPixelAt(uint2 id, uint2 rect_size) {
  const uint n_pixels = rect_size.x * rect_size.y;
  const bool in_rect = id.x < rect_size.x && id.y < rect_size.y;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint idx = id.y * rect_size.x + id.x;
  // R4: the glow pass's start for the pixel (GlowStartAt), none until it takes a glow sample.
  if (in_rect && (glow_count != 0 || LampsLiftedHere())) WorkBuf.Store2(GlowStartAt(n_pixels, idx), uint2(0u, 0u));

  SceneryPixel at;
  at.id = id;
  at.kind = 0u;
  at.need_spec = at.reuse_rough_spec = false;
  at.roughness = 1.0;
  at.f0 = 0.04;
  at.surface = at.normal = 0;
  at.room = NoRoom();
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
  if (valid) {
    at.surface = SurfaceAt(int2(pixel), device_z);
    at.normal = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1),
                           normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - at.surface));
    const float4 gb = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(gb.a * 255.0)) & 15u;
    const float metallic = GameMetallic(gb.r, model);
    at.roughness = max(0.04, GameRoughness(gb.b, model));
    const bool is_skin = GameSkin(model) || model == 2u;
    more_rays = FineDiffuse(model) || BrightPixel(int2(pixel));
    at.kind = (FineDiffuse(model) || model == kGameHair) ? 2u : DynamicSurfaceKind(at.surface);
    is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
    // Where the game owns the reflection, devote the sample entirely to diffuse light.
    const bool trace = TakesReflection(model);
    at.need_spec = trace && OwnReflection(model, metallic, at.roughness, GlossyTier());
    at.reuse_rough_spec = trace && !at.need_spec;
    if (at.reuse_rough_spec) at.f0 = GameF0(GBufferA.Load(int3(pixel, 0)).a, metallic, model, 0.7).x;
  }

  // Glossy work owns [0, n_pixels). Character diffuse owns the other half.
  // Skin, eyes and white cloth take extra rays. Pack those pixels from the far end so hair and
  // clothes can finish independently. Each diffuse pixel belongs to at
  // most one list, even on frames entirely covered by characters.
  const bool is_char = at.kind == 2u;
  const bool defer_spec = valid && at.need_spec;
  const bool defer_char = valid && is_char && !is_metal;
  const uint packed_spec = id.x | (id.y << 15) | (is_char ? 0x40000000u : 0u) | (is_metal ? 0x80000000u : 0u);
  const uint packed_char = id.x | (id.y << 15) | (at.need_spec ? 0x40000000u : 0u);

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

  if (valid) {
    at.room = RoomRound(at.surface, at.normal);
    KeepRoom(idx, at.room);
  }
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

// Where the glow pass's ray starts at the pixel `id` (`off` from its surface), and how bright the game's bake is there.
void KeepGlowStart(uint2 id, uint2 rect_size, float3 off, float4 bake) {
  WorkBuf.Store2(
      GlowStartAt(rect_size.x * rect_size.y, id.y * rect_size.x + id.x),
      uint2(f32tof16(off.x) | (f32tof16(off.y) << 16), f32tof16(off.z) | ((f32tof16(BakeAt(bake)) | 0x8000u) << 16)));
}

// The other pixel of a pair, where the pair's ray is for both.
struct Beside {
  SceneryPixel at;
  bool shares;
};

#if PAIRS
// The two pixels of the pair `pair` (half as many columns as the picture has), the first the one whose ray it is.
// They stand two pixels apart and never touch, each block of 4 x 4 in a way of its own that is drawn anew in every
// frame: Ray Reconstruction takes one bright pixel for noise, but two that touch for something in the scene
// (docs/recon.md, "Two pixels, one ray").
void PairAt(uint2 pair, uint frame, out uint2 first, out uint2 second) {
  static const uint2 kApart[5] = {uint2(2, 0), uint2(2, 1), uint2(2, 2), uint2(0, 2), uint2(1, 2)};
  const uint2 block = uint2(pair.x >> 1, pair.y >> 2);
  const uint drawn = Hash((block.x | (block.y << 16)) ^ Hash(frame ^ 0x2C7E9D41u));
  const uint2 apart = kApart[(drawn >> 16) % 5u];
  // The first half of the block by the axis they are two apart on, then the pixel across.
  const uint2 at = apart.x == 2u ? uint2(pair.x & 1u, pair.y & 3u) : uint2((pair.x & 1u) | (pair.y & 2u), pair.y & 1u);
  const bool turned = ((drawn >> (at.y * 4u + at.x)) & 1u) != 0;
  first = block * 4u + (turned ? at ^ apart : at);
  second = block * 4u + (turned ? at : at ^ apart);
}

// The pixel `at` of a pair whose ray starts at `s`: it shares it where both lie on one surface.
Beside BesideOf(SceneryPixel at, SceneryPixel own, SurfaceRays s) {
  Beside b;
  b.at = at;
  b.shares = dot(at.normal, s.normal) > 0.95 && at.reuse_rough_spec == own.reuse_rough_spec &&
             abs(dot(at.surface - s.surface, s.normal)) < 0.003 * s.distance + 0.1;
  return b;
}

// The light of a ray at the pair's other pixel than it was drawn for (from `s`, along `direction`, by the density
// `density`): it counts there by how often a ray of that pixel's own had gone this way. How `open` the place is, is this
// pixel's.
void LightBeside(Beside b, SurfaceRays s, float3 origin, float3 direction, float density, float3 diffuse, float open,
                 float3 mirrored, bool mirrors, bool to_sky, float first_t, uint2 rect_size, uint frame) {
  const uint2 pixel = PixelOf(b.at.id);
  const float4 bake = EnvironmentIrradianceB[pixel];
  // (What it sees under the other's horizon no ray of the other's finds: the rest makes up for it.)
  const float cosine = saturate(dot(direction, b.at.normal)) / kPi, whole = 2 / (1 + dot(b.at.normal, s.normal));
  EnvironmentIrradianceB[pixel] =
      ShownDiffuse(bake, diffuse * (min(cosine * whole / density, 4) * pre_exposure), b.at.room, open,
                   GBufferB.Load(int3(pixel, 0)).a, pixel, frame);
  if (!b.at.need_spec) {
    const bool rough = b.at.reuse_rough_spec;
    const float weight =
        rough && mirrors ? RoughLobe(b.at.normal, s.surface, direction, b.at.roughness, b.at.f0, density) : 0;
    KeepReflection(b.at.id, rect_size, to_sky ? 0 : mirrored * weight, rough && to_sky ? weight : -1,
                   rough ? first_t : -1);
  }
  if (GlowLightsAt(b.at.id, rect_size) || LampsLiftedHere())
    KeepGlowStart(b.at.id, rect_size, origin - s.surface, bake);
}
#endif

// The diffuse light of the scenery's pixel `own`, whose rays start at `s`, and the reflection of a rough surface by the
// same ray; with them those of the pixel beside it, where that shares it.
void LightScenery(SceneryPixel own, SurfaceRays s, Beside beside, uint2 rect_size, uint frame) {
  const uint2 id = own.id, pixel = PixelOf(id);
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;
  NoteMarks(GBufferB.Load(int3(pixel, 0)).a, false);

  const float3 sky = BounceSky();
  const float diff_em_cap = emissive_on ? 8.0 : 0.0;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  const RoomAt room = own.room;
  DayShow(room);
  float diff_first_t = -1.0;
  bool start_checked;
  float3 ray_origin = OpenRayOrigin(s, start_checked);
  // The ray's weights in the two lights it serves (RoughRay): 1 and none for a cosine ray of the diffuse light alone.
  float diff_weight = 1.0, spec_weight = 0.0;
  // Rays a pixel (RecordPathIndirect's bits 1-3, by the quality: docs/plan.md, "Steady noise"): Ray Reconstruction
  // settles a cut's light as fast as its input's noise lets it, so the diffuse light is a mean of that many rays,
  // this the first of them. Rough dielectrics use a mixture for the two lobes (RoughRay).
  const uint rays = PAIRS ? 1u : 1u + ((rays_and_frame >> 1) & 7u);
  const bool rough = own.reuse_rough_spec && (samples_pitch & 2048u) == 0;
  float3 direction;
  if (rough) {
    direction = RoughRay(s, pixel, frame, own.roughness, own.f0, diff_weight, spec_weight);
  } else {
    direction = rays > 1u ? SectorRay(s, pixel, frame, 0u, rays) : RayDirectionWhite(s, pixel, frame, 0u);
    spec_weight = 1.0;  // (tests' bit 2048: the cosine ray's light unweighted, as until stage 7 item 5)
  }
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
  // Stage 7 item 6: the glow lights' light at the pixel, in place of the glow the ray took off a glowing prop
  // (g_first_glow; the rough reflection the ray serves keeps it), added by the glow pass (R4, PathGlow) from the start
  // left for it here.
  const bool glow_here = GlowLightsAt(id, rect_size);
  const float3 unlit = ray_rad - (glow_here ? g_first_glow : 0);
  float3 diff_rad = unlit * diff_weight;
  float3 ends = RayEnd(diff_first_t);
  if (picture == 4u && !(ends.x + ends.y > 0)) diff_rad = 0;
  const bool first_dynamic = g_first_dynamic;  // (the further rays below set it again)
  const bool health_pixel = (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);  // (a 4x4 stride)
  // (The plain mean over the rays, whatever their weights in our light: where nothing stands near, the fill is steady.)
  float fill_open = FillOpen(diff_first_t);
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
  if (rays > 1u) {  // the further rays, their diffuse light and openness averaged with the first's
    [loop] for (uint r = 1u; r < rays; ++r) {
      float w = 1.0, sw = 0;
      float3 d = rough ? RoughRay(s, pixel, frame, own.roughness, own.f0, w, sw, r) : SectorRay(s, pixel, frame, r, rays);
      if (picture == 3u || picture == 9u) d = direction;
      float t;
      const float3 l = GatherRaySharcFast(ray_origin, d, sky, state, t, trace_mask, true, diff_em_cap, false);
      float3 v = (l - (glow_here ? g_first_glow : 0)) * w;
      const float3 end = RayEnd(t);
      ends += end;
      if (picture == 4u && !(end.x + end.y > 0)) v = 0;
      diff_rad += v;
      fill_open += FillOpen(t);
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
    fill_open /= float(rays);
  }
#if PAIRS
  if (beside.shares) {
    const float density = max(dot(direction, s.normal), 0.05) / (kPi * diff_weight);
    LightBeside(beside, s, ray_origin, direction, density, unlit, fill_open, mirrored, spec_weight > 0, to_sky,
                diff_first_t, rect_size, frame);
  }
#endif

  float3 irradiance = diff_rad;
  const float4 bake = EnvironmentIrradianceB[pixel];  // (the game's)
  // The cache's health (probes_common.hlsli): our light at the pixels of a 4x4 stride against the bake there (and a
  // bake that is our own output, its alpha ours: the game's SampleGI did not write the pixel this frame).
  if (health_pixel && own.kind == 0u && !first_dynamic && bake.a != 0.0 && pre_exposure > 0.0) {
    const float baked = Luminance(max(bake.rgb, 0.0)) / pre_exposure, ours = Luminance(irradiance);
    HealthCount(kHealthPixels, true);
    HealthCount(kHealthPixelsOurs, bake.a > 1.5);
    HealthCount(kHealthPixelsBright, ours > 16 * baked + 1);
    HealthMost(kHealthPixelMost, ours);
    HealthMost(kHealthBakeMost, baked);
    HealthMost(kHealthPreExposure, pre_exposure);
    HealthSum(kHealthPixelSum, ours);
    HealthSum(kHealthBakeSum, baked);
  }
  if (picture == 2u || picture == 3u)  // (as bright as the game's light there where every ray does it, four times that)
    irradiance = ends * (4 * Luminance(bake.rgb) / (rays * pre_exposure));
  if (picture == 9u) irradiance = ray_rad / max(kNeutralAlbedo, 0.01);
  if (picture == 10u || picture == 12u) irradiance = picture == 10u ? 300.0 : 0.0;
  if (picture == 11u) irradiance = 0;  // (the bake alone: the composite has it, by the mark)
  if (picture == 13u || picture == 14u) {
    const DayAt place = DayPlace(s.surface, 0.75 * s.normal, state);
    irradiance = picture == 13u ? DayBrings(place, s.normal) : DayMost(place);
  }
  if (picture == 8u) {
    float3 cell, glow;
    irradiance = BounceLight(s.over, s.geometric, state, cell, glow) ? cell : 0;
  }
  EnvironmentIrradianceB[pixel] =
      picture > 1u ? float4(min(irradiance * pre_exposure, 60000.0),
                            picture == 11u && GameBake(bake) ? MarkOf(Luminance(max(bake.rgb, 0)), 1, 0.5) : 2.0)
                    : ShownDiffuse(bake, irradiance * pre_exposure, room, fill_open, GBufferB.Load(int3(pixel, 0)).a,
                                   pixel, frame);
  if (glow_here || LampsLiftedHere()) KeepGlowStart(id, rect_size, ray_origin - s.surface, bake);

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
      GlowSquare(uint2(PAIRS ? tid.x * 2u : tid.x, tid.y) & ~3u, rect_size) != (PAIRS ? 0u : 1u))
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
  NoteMarks(gb.a, is_char);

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
  const bool static_only = (old_squares & (1u << GlowSquare(id, rect_size))) != 0;

  const RoomAt room = KeptRoom(p_idx);
  float hit;
  const float4 glossy = GlossySample(s, room, pixel, frame, v, nov, f0, roughness, alpha, trace_mask, s_rays,
                                     emissive_cap, sky_to_composite, static_only, (samples_pitch & 2048u) != 0, hit);
  const float3 rad = glossy.rgb;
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
  if (is_metal)
    EnvironmentIrradianceB[pixel] = ShownDiffuse(EnvironmentIrradianceB[pixel], 0, room, 1, gb.a, pixel, frame);
}

#elif PATH_INDIRECT_CHAR

#ifndef BRIGHT_BOOST
#define BRIGHT_BOOST 2
#endif
static const uint kBrightBoost = BRIGHT_BOOST;  // a power of two: white cloth's rays, in Quality too
#include "far_light.hlsli"

// Character diffuse with a 100 cm static lookup and an 8 m moving-wall test.
// Glossy and metallic materials have a separate specular sample in PathIndirectSpec.
[numthreads(64, 1, 1)] void PathIndirectChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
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
  NoteMarks(material, true);

  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  // (Read here for what the day is raised by, and again at the end for what the room lacks. With both kept from here on
  // NVIDIA's driver makes another program of this pass, a sixth slower: docs/lighting-tests.md.)
  DayShow(KeptRoom(p_idx));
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
  const uint d_rays =
      (test_bits & 16u) != 0 ? 8u << boost : normal << max(more, min(1u, more) + (warming ? 1u : 0u));
  const bool net = (test_bits & 256u) == 0;
  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  float fill_open = 0.0;
  const float diff_em_cap = emissive_on ? 5.0 : 0.0;
  // Tests (the add-on's pt_debug 65536, 131072, here samples_pitch's bits 18, 19): the characters as without the
  // glow lights on one colour of squares only, the even ones or the odd, the environment's kept; both bits, everywhere.
  const uint char_off = (samples_pitch >> 18) & 3u;
  // A moving interior can enclose the whole view and still be absent from the probes. Look across
  // the cabin for its walls before handing an open direction to the static field at one metre.
  // Tests: pt_debug 1 and 8 keep the old reach on even and odd squares respectively, 9 everywhere.
  const uint short_reach = (test_bits & 1u) | ((test_bits >> 2) & 2u);
  const bool old = (short_reach & (1u << GlowSquare(id, rect_size))) != 0;
  const float dynamic_reach = !old && (trace_mask & kDynamic) != 0 ? kMovingReach : 0.0;
  const bool omit_moving = (samples_pitch & 0x2000000u) != 0 && GlowSquare(id, rect_size) == 0;
  float4 known = 0;
  float3 unlearned = 0;
  // Hair's reflection too, off its lobe over strands thinner than a pixel: of dark hair's ambient light it is more than
  // half, and the game's would be the one light on it at the level of the bake.
  const bool mirrors = !has_spec && model != 0u;
  // The light where the open rays end, for all of them at once (far_light.hlsli). Tests: pt_debug 16777216 has each
  // look for itself, as before.
  bool at_once = d_rays <= 32u && (samples_pitch & 0x10000000u) == 0;
  OpenWays ways = NoWays(d_rays);
  FarLight far_light = (FarLight)0;
  const bool glow_here = GlowLightsAt(id, rect_size) &&
                         (char_off == 0u || (char_off != 3u && GlowSquare(id, rect_size) != char_off - 1u));
  const uint start = state;
  [loop] for (uint look = 0u; look < 2u; ++look) {
    [loop] for (uint r = 0u; r < d_rays; ++r) {
      float first_t = -1.0;
      const float3 direction = net ? RayDirectionNet(s, pixel, frame, r, firstbithigh(d_rays))
                                   : RayDirectionStratified(s, pixel, frame, r, d_rays);
      const float3 rad = GatherRaySharcFast(ray_origin, direction, sky, state, first_t, trace_mask, true, diff_em_cap,
                                            false, kCharReach, dynamic_reach, body, at_once, own_hair);
      AddWay(ways, r, direction);
      if (!omit_moving || !g_first_dynamic)
        diff_rad += rad - (glow_here ? g_first_glow : 0);  // the glow lights' light below in its place
      if (!omit_moving && g_first_dynamic) {
        if (g_first_learned)
          known += float4(g_first_material, 1);
        else
          unlearned += g_first_material;
      }
      fill_open += FillOpen(first_t);
      if (r == 0u) diff_first_t = first_t;
    }
    if (!at_once || ways.open == 0u || FarLightAt(s, ray_origin, kCharReach, ways, far_light)) break;
    // No probe there knows it yet: the rays once more, each on to what it meets.
    at_once = false;
    state = start;
    diff_rad = unlearned = 0;
    known = 0;
    fill_open = 0;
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
  // One glow sample beside the diffuse rays: a sample for each ray (session 112) gave 6 +- 3% fewer specks on
  // Cloud's sprint once the samples took the box's way too, no less grain, for 0.07-0.13 ms (docs/plan.md).
  if (glow_here)
    diff_rad += GlowsOverPi(s.surface, s.normal, ray_origin, trace_mask, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz,
                            GlowBoxAt(id, rect_size), state);
  // And of the lamps' light beside their own. (More of its rays than on the scenery: the game blurs a skin's light, and
  // what is left of a few bright pixels is patches.)
  if (LampsLiftedHere())
    diff_rad += AddedHere(s.surface, s.normal, ray_origin, trace_mask, BakeAt(EnvironmentIrradianceB[pixel]), 4.0, 0.125,
                          kPeopleMost / max(pre_exposure, 1e-9), state);
  // What stands near by the rays, the rest at once: what of it falls on the surface, and what that mirrors.
  float3 mirrored = diff_rad;
  if (at_once && ways.open != 0u) {
    float3 far, far_mirrored;
    FarLightOn(s, pixel, frame, net, ray_origin, far_light, ways, mirrors, model, state, far, far_mirrored);
    diff_rad += far;
    mirrored += far_mirrored;
  }
  if ((test_bits & 2u) != 0) diff_rad = 0;
  EnvironmentIrradianceB[pixel] =
      ShownDiffuse(EnvironmentIrradianceB[pixel], diff_rad * pre_exposure, KeptRoom(p_idx), fill_open * inv_d, material,
                   pixel, frame);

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
}

#elif PATH_GLOW

// Pass 3 (R4, docs/plan.md; stage 7 item 6): the glow lights' sample of each pixel the base pass left a start for
// (GlowStartAt), in a pass of its own, where a ray the roulette skips saves its share of the rays' cost
// (in the base pass a ray cost its wave's slowest lane: a roulette there saved nothing). The walk and the light's
// direction (glow_lights.hlsli's GlowSample), then a roulette on the light that direction would bring against the
// bake's at the pixel: kept at kGlowKeep times its share of it times the light's learned factor (its visibility to the
// half, over inv_radius in the lamps' copy: glow::Lights::Learn; with the walk's picks a light's rays go as its
// visibility), at least kGlowKeepLeast, and over that chance when kept. The kept sample is traced (GlowMeets); what
// meets its light is added to the pixel's irradiance. The counts for the learned visibility (glow::Lights::Learn) at
// the pixels of a 4x4 stride turning a frame: a light's samples through its box, those kept and traced, those met.
static const float kGlowKeep = 2.0, kGlowKeepLeast = 1.0 / 16;

// One of a counted pixel's counts (glow_shared.h: 0 through its light's box, 1 kept and traced, 2 met), in its copy.
void GlowSeenAdd(uint light, uint which, uint2 id) {
  const uint copy = ((id.x >> 2) + (id.y >> 2) * 5u) % FF7RT_GLOW_SEEN_STRIPES;  // (its 4x4 block's)
  WorkBuf.InterlockedAdd(kGlowSeenAt + 16 + (copy * FF7RT_GLOW_MAX_LIGHTS + light) * 12 + which * 4, 1u);
}

[numthreads(8, 8, 1)] void PathGlow(uint3 thread : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 id = thread.xy;
  if (id.x >= rect_size.x || id.y >= rect_size.y || !ProbesWork()) return;  // (the base pass left no starts then)
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint2 start = WorkBuf.Load2(GlowStartAt(n_pixels, id.y * rect_size.x + id.x));
  if ((start.y >> 31) == 0) return;
  const uint frame = rays_and_frame >> 16;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  // The pixel's point and shading normal (SurfaceRaysAt's), its rays' start and the bake's light (the base pass's).
  const float3 surface = SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0)));
  const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
  const float3 normal = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), normalize(to_camera));
  const float3 origin = surface + float3(f16tof32(start.x), f16tof32(start.x >> 16), f16tof32(start.y));
  const float bake = f16tof32((start.y >> 16) & 0x7FFFu);

  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;
  const bool counted = (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x61C8u)));
  float3 comes = 0;
  uint light;
  float3 dir, glow;
  float t_in, t_out;
  bool met = false;
  if (GlowLightsAt(id, rect_size) &&
      GlowSample(surface, normal, origin, pre, GlowBoxAt(id, rect_size), state, light, dir, t_in, t_out, glow)) {
    if (counted) GlowSeenAdd(light, 0u, id);
    const float shown = asfloat(LampsIn.Load(FF7RT_GLOW_LIGHTS_AT + light * 64 + 12));  // (its learned factor)
    const float keep =
        bake > 0.0 ? clamp(kGlowKeep * Luminance(glow) * shown / bake, kGlowKeepLeast, 1.0) : 1.0;
    if (GlowRandom(state) < keep) {
      glow /= keep;
      met = GlowMeets(FF7RT_GLOW_LIGHTS_AT + light * 64, origin, dir, t_in, t_out, trace_mask);
      if (counted) {
        GlowSeenAdd(light, 1u, id);
        if (met) GlowSeenAdd(light, 2u, id);
      }
      if (met) comes = glow;
    }
  }
  if (LampsLiftedHere())
    comes += AddedHere(surface, normal, origin, trace_mask, bake, kGlowKeep, kGlowKeepLeast, 0.0, state);
  if (any(comes > 0)) {  // (into the base pass's: ShownDiffuse)
    const float4 was = EnvironmentIrradianceB[pixel];
    EnvironmentIrradianceB[pixel] = float4(min(was.rgb + comes * (pre_exposure * BouncedLevel()), 60000.0), was.a);
  }
  if (counted) {
    HealthCount(kHealthGlowBright, met && Luminance(glow) > 8 * bake + 1);
    HealthMost(kHealthGlowMost, met ? Luminance(glow) : 0.0);
    HealthSum(kHealthGlowSum, met ? Luminance(glow) : 0.0);
  }
}
#endif
