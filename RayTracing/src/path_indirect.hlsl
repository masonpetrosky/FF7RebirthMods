// Stage 7 Software-SER 3-pass PathIndirect (shared probes root signature; src/probes.cpp):
//   Pass 1 (PATH_INDIRECT_BASE): full-res 1-ray SHaRC environment diffuse + 2-queue warp compaction
//     ([0..n_pixels) glossy/metallic specular; [n_pixels..2*n_pixels) character diffuse).
//   Pass 2a (PATH_INDIRECT_SPEC): compacted glossy/metallic specular (exact GGX VNDF + direct sun/RIS lamps +
//     DDGI far-field + 2nd-bounce metallic continuation + fractional sky handoff to Composite).
//   Pass 2b (PATH_INDIRECT_CHAR): character diffuse (more rays on skin, bake floor, rough-spec reuse).
//   Pass 3 (PATH_GLOW, R4): the glow lights' sample at each of the base pass's pixels, its ray kept by a roulette on
//     its light against the bake's (beside 2a and 2b: the pixels it writes are the base pass's alone).
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
#include "floor.hlsli"
#include "game_surface.hlsli"
#include "ggx.hlsli"

// Independent RT presets share the indirect dispatch only while both effects are enabled.
// Path tracing has its own direct pass and more latitude for diffuse changes to the bake.
bool JointRt() { return (rays_and_frame & 64u) != 0; }
bool HighGloss() { return (rays_and_frame & 128u) != 0; }

float GlossyCut(uint quality) {
  return quality == 0u ? 0.20 : quality == 1u ? 0.35 : 0.45;
}

#include "glossy.hlsli"
// Whether the glow lights light the pixel `id` of the view (stage 7 item 6: their light in place of the glow a ray
// took off a glowing prop). Tests (the add-on's pt_debug 32, 32768): on one colour of squares only, the even ones
// (column and row adding up even) or the odd, the others as with GlowLights=0 (the glow a ray meets, capped); both
// bits, on none. The squares are reflections.hlsl's for the hold (kHeldSquares across the view), so a film holds both
// forms in every frame (tools/film.py --squares); the floor's fit takes both, and the bounce cache's cells keep them.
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

// The diffuse colour RoughRay takes a surface to have (the passes do not read the base colour), and the least and
// the most of the frames it gives the lobe.
#ifndef ROUGH_ALBEDO
#define ROUGH_ALBEDO 0.3
#endif
static const float kRoughLobeLeast = 0.1, kRoughLobeMost = 0.6;

// A rough dielectric's one ray a frame, for its diffuse and its specular light at once (one-sample multiple importance
// sampling; white noise a pixel and frame, RayDirectionWhite's own numbers): from the GGX lobe's visible normals in a
// share of the frames (a reflection below the shading plane mirrored above it), else cosine-weighted. The share is
// the specular light's part of what the surface gives back (the composite's factor against a diffuse colour of
// ROUGH_ALBEDO): then a ray's weight in the two lights together is nearly the same wherever it goes, and their sum's
// noise is the light's own. `diff_weight` and `spec_weight` are what the ray's light counts for in each light: that
// light's own density over the mixture's, the specular one over the lobe's mean weight as well (GgxMeanWeight).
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

// Cosine sampling for the player presets. Visit the same half (two rays)
// or quadrant of the azimuth/radius-squared square (four rays) at a time
// in a block. Each pixel still covers every cell and each marginal stratum
// once. Sharing an individual sample or a radial permutation across the
// block would leave grain that reinforces across pixels under reconstruction.
float3 SectorRay(SurfaceRays s, uint2 pixel, uint frame, uint i, uint n) {
  if ((probe_flags & kBakeGuided) == 0 || (n != 4 && n != 2)) return RayDirectionStratified(s, pixel, frame, i, n);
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

// First pass. Trace diffuse light on scenery, then queue glossy and
// character samples. The two follow-up passes can run concurrently.
[numthreads(8, 8, 1)] void PathIndirectBase(uint3 tid : SV_DispatchThreadID) {
  const bool worked = ProbesWork();
  const uint frame = rays_and_frame >> 16;
  if (tid.x == 0 && tid.y == 0) {
    Out.Store(4u, worked ? 1u : 0u);
    // The glossy parts' motion counts start at 0 with the frame's mark, as reflections.hlsl's Begin leaves them (its
    // kMotionAt, 36 words from byte 144): ReflectHold counts into them at the composite.
    [unroll] for (uint m = 0; m < 8u; ++m) Out.Store4(144u + m * 16u, uint4(0u, 0u, 0u, 0u));
    Out.Store4(272u, uint4(0u, 0u, 0u, 0x10000u | frame));
  }
  if (!worked) return;

  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const bool sky_to_composite = (rays_and_frame & 0x2000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  const uint2 id = tid.xy;
  const bool in_rect = id.x < rect_size.x && id.y < rect_size.y;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint idx = id.y * rect_size.x + id.x;
  const uint frame_at = kSpecListOffset + n_pixels * 4u + idx * 8u;
  const uint hit_at = kSpecListOffset + n_pixels * kSpecHitOffset + idx * 4u;
  // R4: the glow pass's start for the pixel (floor.hlsli's GlowStartAt), none until it takes a glow sample below.
  if (in_rect && glow_count != 0) WorkBuf.Store2(GlowStartAt(n_pixels, idx), uint2(0u, 0u));

  float device_z = 0.0;
  bool valid = false;
  if (in_rect) {
    device_z = Depth.Load(int3(pixel, 0));
    if (device_z > 0.0) {
      valid = true;
    } else {
      Out.Store2(frame_at, uint2(0u, 0u));
      Out.Store(hit_at, asuint(65504.0));
    }
  }

  SurfaceRays s = (SurfaceRays)0;
  uint kind = 0u;
  bool is_metal = false;
  bool need_diff = false;
  bool subsurface = false;
  bool need_spec = false;
  bool reuse_rough_spec = false;
  float roughness = 1.0;
  float f0 = 0.04;

  if (valid) {
    s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    const float4 gb = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(gb.a * 255.0)) & 15u;
    const float metallic = GameMetallic(gb.r, model);
    roughness = max(0.04, GameRoughness(gb.b, model));
    const bool is_skin = GameSkin(model) || model == 2u;
    subsurface = FineDiffuse(model);
    kind = (subsurface || model == kGameHair) ? 2u : DynamicSurfaceKind(s.surface);
    is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
    need_diff = !is_metal;
    // Use the same SSR decision as the resolve. Where the game owns
    // the reflection, devote the sample entirely to diffuse light.
    const bool trace = model != kGameHair && model != 0u &&
                       ((probe_flags & kBakeGuided) == 0 || TracedReflection(pixel, roughness, metallic));
    const float cut = GlossyCut(JointRt() ? (HighGloss() ? 2u : 1u) : quality);
    need_spec = trace && !is_skin && (metallic >= 0.10 || roughness < cut);
    reuse_rough_spec = trace && !need_spec;
    if (reuse_rough_spec) f0 = GameF0(GBufferA.Load(int3(pixel, 0)).a, metallic, model, 0.7).x;
  }

  // Glossy work owns [0, n_pixels). Character diffuse owns the other half.
  // Skin and eyes take extra rays after a camera cut and check moving hits
  // for reflected light. Pack those pixels from the far end so hair and
  // clothes can finish independently. Each diffuse pixel belongs to at
  // most one list, even on frames entirely covered by characters.
  const bool is_char = kind == 2u;
  const bool defer_spec = valid && need_spec;
  const bool defer_char = valid && is_char && need_diff;
  const uint packed_spec = id.x | (id.y << 15) | (is_char ? 0x40000000u : 0u) | (is_metal ? 0x80000000u : 0u);
  const uint packed_char = id.x | (id.y << 15) | (need_spec ? 0x40000000u : 0u);
  {
    const uint s_lanes = WaveActiveCountBits(defer_spec), s_before = WavePrefixCountBits(defer_spec);
    uint s_base = 0;
    if (WaveIsFirstLane() && s_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt, s_lanes, s_base);
    s_base = WaveReadLaneFirst(s_base);
    if (defer_spec) WorkBuf.Store(kPixelListAt + (s_base + s_before) * 4, packed_spec);

    const bool regular = defer_char && !subsurface;
    const uint c_lanes = WaveActiveCountBits(regular), c_before = WavePrefixCountBits(regular);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (regular) WorkBuf.Store(kPixelListAt + (n_pixels + c_base + c_before) * 4, packed_char);

    const bool extra = defer_char && subsurface;
    const uint e_lanes = WaveActiveCountBits(extra), e_before = WavePrefixCountBits(extra);
    uint e_base = 0;
    if (WaveIsFirstLane() && e_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 8, e_lanes, e_base);
    e_base = WaveReadLaneFirst(e_base);
    if (extra) WorkBuf.Store(kPixelListAt + (2u * n_pixels - 1u - (e_base + e_before)) * 4, packed_char);
  }

  if (!valid || is_char || !need_diff) return;

  const float3 sky = BounceSky();
  const float diff_em_cap = emissive_on ? 8.0 : 0.0;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  float diff_first_t = -1.0;
  bool start_checked;
  float3 ray_origin = OpenRayOrigin(s, start_checked);
  // The ray's weights in the two lights it serves (RoughRay): 1 and none for a cosine ray of the diffuse light alone.
  float diff_weight = 1.0, spec_weight = 0.0;
  // Rays a pixel (RecordPathIndirect's bits 1-3, by the quality: docs/plan.md, "Steady noise"): Ray Reconstruction
  // settles a cut's light as fast as its input's noise lets it, so the diffuse light is a mean of that many rays,
  // stratified (RayDirectionStratified), this the first of them (and the rough reflection's alone, RoughRay).
  const uint rays = 1u + ((rays_and_frame >> 1) & 7u);
  const bool rough = reuse_rough_spec && (samples_pitch & 2048u) == 0;
  float3 direction;
  if (rough) {
    direction = RoughRay(s, pixel, frame, roughness, f0, diff_weight, spec_weight);
  } else {
    direction = rays > 1u ? SectorRay(s, pixel, frame, 0u, rays) : RayDirectionWhite(s, pixel, frame, 0u);
    spec_weight = 1.0;  // (tests' bit 2048: the cosine ray's light unweighted, as until stage 7 item 5)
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
  // left for it here; the floor's fit takes the glow sample's light off there (GlowFitBits).
  const bool glow_here = GlowLightsAt(id, rect_size);
  float3 diff_rad = (ray_rad - (glow_here ? g_first_glow : 0)) * diff_weight;
  const bool first_dynamic = g_first_dynamic;  // (the further rays below set it again)
  const bool health_pixel = (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);  // (a 4x4 stride)
  float open = (diff_first_t < 0.0 || diff_first_t > kFloorOcclusion) ? diff_weight : 0.0;
  // The floor's fit takes one ray alone, as one ray's fit does: its sample is that ray's difference where it is
  // open (the rays' mean where any is open, over their mean openness, fitted it about twice as high: the light 11%
  // over with four rays, docs/plan.md, "Steady noise"). The floor's light below takes all the rays' openness.
  // Pick the fitted ray independently. Always using the first would
  // estimate the floor from just one sector in an entire 8x4 block.
  const bool strata = !rough && (probe_flags & kBakeGuided) != 0 && (rays == 4u || rays == 2u);
  const uint fit_index = strata ? Hash((pixel.x | (pixel.y << 16)) ^ Hash(frame ^ 0x96fd6edbu)) & (rays - 1u) : 0u;
  float3 fit_rad = diff_rad;
  float fit_open = open;
  if (rays > 1u) {  // the further rays, their diffuse light and openness averaged with the first's
    [loop] for (uint r = 1u; r < rays; ++r) {
      float w = 1.0, sw;
      const float3 d =
          rough ? RoughRay(s, pixel, frame, roughness, f0, w, sw, r) : SectorRay(s, pixel, frame, r, rays);
      float t;
      const float3 l = GatherRaySharcFast(ray_origin, d, sky, state, t, trace_mask, true, diff_em_cap, false);
      const float3 v = (l - (glow_here ? g_first_glow : 0)) * w;
      const float o = (t < 0.0 || t > kFloorOcclusion) ? w : 0.0;
      diff_rad += v;
      open += o;
      if (r == fit_index) {
        fit_rad = v;
        fit_open = o;
      }
    }
    diff_rad /= float(rays);
    open /= float(rays);
  }

  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 irradiance = diff_rad;
  const float4 bake = (glow_here || health_pixel || floor_on) ? EnvironmentIrradianceB[pixel] : 0;  // (the game's)
  uint fit_bits = 0;  // the glow pass's part of the pixel's fit (GlowFitBits)
  float3 floor_light = 0;
  if (floor_on) {
    // Every pixel's sample: the one ray's difference whole where it is open (`open` its weight, the sums' share of
    // the floor), into its cell's slot for the way it faces; the glow pass takes the glow sample's light off.
    uint cell_i = 0;
    const bool fits = !first_dynamic && kind == 0u && pre_exposure > 0.0 && GameBake(bake) &&
                      FloorIndex(int3(floor(world / kFloorCell)), cell_i);
    const uint slot = FloorBin(s.normal);
    const float3 diff = FloorFitSample(bake.rgb / pre_exposure, fit_rad, fit_open > 0.0 ? 1.0 : 0.0);
    FloorFitAdd(fits && all(isfinite(diff)), cell_i, slot, diff, fit_open, true);
    fit_bits = GlowFitBits(fits && all(isfinite(diff)) && fit_open > 0.0, slot);
    floor_light = FloorAt(world, s.normal, 0u) * (open * kEnvFloorGain);
    irradiance += floor_light;
  }
  // The cache's health (probes_common.hlsli): our light at the pixels of a 4x4 stride against the bake there (and a
  // bake that is our own output, its alpha ours: the game's SampleGI did not write the pixel this frame).
  if (health_pixel && kind == 0u && !first_dynamic && bake.a != 0.0 && pre_exposure > 0.0) {
    const float baked = Luminance(max(bake.rgb, 0.0)) / pre_exposure, ours = Luminance(irradiance);
    HealthCount(kHealthPixels, true);
    HealthCount(kHealthPixelsOurs, bake.a > 1.5);
    HealthCount(kHealthPixelsBright, ours > 16 * baked + 1);
    HealthCount(kHealthPixelsFloor, Luminance(floor_light) > 2 * baked + 1);
    HealthMost(kHealthPixelMost, ours);
    HealthMost(kHealthBakeMost, baked);
    HealthMost(kHealthPreExposure, pre_exposure);
    HealthSum(kHealthPixelSum, ours);
    HealthSum(kHealthBakeSum, baked);
    HealthSum(kHealthFloorSum, Luminance(floor_light));
  }
  EnvironmentIrradianceB[pixel] = DiffuseOutput(EnvironmentIrradianceB[pixel], irradiance * pre_exposure,
                                               (probe_flags & kBakeGuided) != 0, !JointRt(), BakeTest(probe_flags >> 6, pixel));
  if (glow_here) {
    const float3 off = ray_origin - s.surface;
    const float bake_light =
        GameBake(bake) && pre_exposure > 0.0 ? min(Luminance(max(bake.rgb, 0.0)) / pre_exposure, 60000.0) : 0.0;
    WorkBuf.Store2(GlowStartAt(n_pixels, idx), uint2(f32tof16(off.x) | (f32tof16(off.y) << 16),
                                                     f32tof16(off.z) |
                                                         (((f32tof16(bake_light) & ~0xFu) | fit_bits | 0x8000u) << 16)));
  }

  if (!need_spec) {
    if (reuse_rough_spec) {
      // A ray into the sky: no light of ours, and its weight the share of the composite's own sky reflection.
      const bool spec_sky = sky_to_composite && diff_first_t < 0.0;
      const float3 spec_rgb = spec_sky ? 0 : ray_rad * spec_weight;
      const float w_out = spec_sky ? -(2.0 + min(spec_weight, kSkyShareMax)) : 1.0;
      Out.Store2(frame_at, uint2(f32tof16(min(spec_rgb.r, 60000.0)) | (f32tof16(min(spec_rgb.g, 60000.0)) << 16),
                                 f32tof16(min(spec_rgb.b, 60000.0)) | (f32tof16(w_out) << 16)));
      Out.Store(hit_at, asuint(diff_first_t >= 0.0 ? diff_first_t : 65504.0));
    } else {
      Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
      Out.Store(hit_at, asuint(65504.0));
    }
  }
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
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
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
  // Ease broad lobes into the probe estimate used by rough reflections. Otherwise worn
  // paint switches light abruptly at the queue boundary. Metals always have their own
  // rays, so use the high-quality transition for them on every preset.
  const float cut = GlossyCut(metallic >= 0.10 ? 2u : (rays_and_frame >> 4) & 3u);
  const float check_share = 1.0 - (JointRt() ? smoothstep(0.25, 0.55, roughness) :
                                              smoothstep(cut - 0.20, cut, roughness));

  float hit;
  const float4 glossy = GlossySample(s, pixel, frame, v, nov, f0, roughness, alpha, trace_mask, s_rays, emissive_cap,
                                     sky_to_composite, static_only, check_share, (samples_pitch & 2048u) != 0, hit);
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
  if (is_metal) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float open = hit > kFloorOcclusion ? 1.0 : 0.0;  // a miss is 65504
    const float3 irradiance =
        floor_on ? FloorAt(world, s.normal, is_char ? 1u : 0u) * (open * (is_char ? kCharFloorGain : kEnvFloorGain)) : 0;
    EnvironmentIrradianceB[pixel] = DiffuseOutput(EnvironmentIrradianceB[pixel], irradiance * pre_exposure,
                                               (probe_flags & kBakeGuided) != 0, !JointRt(), BakeTest(probe_flags >> 6, pixel));
  }
}

#elif PATH_INDIRECT_CHAR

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
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;

  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  const float3 sky = BounceSky();
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;

  // The game's subsurface filter blurs noise into patches before RR sees
  // it. Double the rays for skin and eyes. With the local bake as an anchor,
  // spend the additional samples on the two frames after a camera cut,
  // before RR has a history. Keep the raw research path for comparisons.
  const uint test_bits = samples_pitch & 0xFFFFu;
  const bool skin = GameSkin(model);
  const bool subsurface = FineDiffuse(model);
  const bool guided = (probe_flags & kBakeGuided) != 0 && (test_bits & 16u) == 0;
  const bool warming = (samples_pitch & 0x8000000u) != 0;
  const uint boost = subsurface ? (samples_pitch >> 16) & 3u : 0u;
  const uint normal = quality >= 2u ? 2u : 1u;
  const uint d_rays = guided ? normal << (min(1u, boost) + (warming ? 1u : 0u))
                             : ((test_bits & 16u) ? 8u : normal * 2u) << boost;
  const bool net = (test_bits & 256u) == 0;
  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  float open_sum = 0.0;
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
  // Skin reuses these rays for its reflection. A moving wall lit by the static field
  // alone puts an outdoor reflection over even the darkest marks on the skin.
  const bool check_moving = skin && (trace_mask & kDynamic) != 0;
  float3 reflection_delta = 0, unlearned_delta = 0;
  float4 known = 0;
  float3 unlearned = 0;
  const bool glow_here = GlowLightsAt(id, rect_size) &&
                         (char_off == 0u || (char_off != 3u && GlowSquare(id, rect_size) != char_off - 1u));
  [loop] for (uint r = 0u; r < d_rays; ++r) {
    float first_t = -1.0;
    const float3 direction = net ? RayDirectionNet(s, pixel, frame, r, firstbithigh(d_rays))
                                 : RayDirectionStratified(s, pixel, frame, r, d_rays);
    const float3 rad = GatherRaySharcFast(ray_origin, direction, sky, state, first_t, trace_mask, true, diff_em_cap,
                                          false, 100.0, dynamic_reach, check_moving);
    if (!omit_moving || !g_first_dynamic)
      diff_rad += rad - (glow_here ? g_first_glow : 0);  // the glow lights' light below in its place
    if (!omit_moving && g_first_dynamic) {
      if (g_first_learned) {
        known += float4(g_first_material, 1);
        reflection_delta += g_reflection_delta;
      } else {
        unlearned += g_first_material;
        unlearned_delta += g_reflection_delta;
      }
    }
    open_sum += (first_t < 0.0 || first_t > kFloorOcclusion) ? 1.0 : 0.0;
    if (r == 0u) diff_first_t = first_t;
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
  reflection_delta += estimate * unlearned_delta;
  diff_rad *= inv_d;
  // One glow sample beside the diffuse rays: a sample for each ray (session 112) gave 6 +- 3% fewer specks on
  // Cloud's sprint once the samples took the box's way too, no less grain, for 0.07-0.13 ms (docs/plan.md).
  if (glow_here)
    diff_rad += GlowsOverPi(s.surface, s.normal, ray_origin, trace_mask, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz,
                            GlowBoxAt(id, rect_size), state);
  const float open = open_sum * inv_d;
  float3 irradiance = diff_rad;
  if (floor_on) {
    const float4 bake = EnvironmentIrradianceB[pixel];
    uint cell_i = 0;  // (the characters' samples on a 4x4 stride turning a frame)
    const bool fits = !g_first_dynamic && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u) &&
                      GameBake(bake) && pre_exposure > 0.0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i);
    const float3 diff = FloorFitSample(bake.rgb / pre_exposure, diff_rad, open);
    FloorFitAdd(fits && all(isfinite(diff)), cell_i, kFloorBins, diff, open, true);
    irradiance += FloorAt(world, s.normal, 1u) * (open * kCharFloorGain);
  }
  if ((test_bits & 2u) != 0) irradiance = 0;
  EnvironmentIrradianceB[pixel] = DiffuseOutput(EnvironmentIrradianceB[pixel], irradiance * pre_exposure,
                                               (probe_flags & kBakeGuided) != 0, !JointRt(), BakeTest(probe_flags >> 6, pixel), skin);

  if (!has_spec) {
    if (model != kGameHair && model != 0u) {
      // The extra hop has no direct light at its endpoint. Using it at full strength
      // crushed the shadow side of the face. Keep some of the original field here,
      // leaving diffuse fill, emission and the light through openings alone.
      const float kSkinCheckShare = 0.60;
      const float3 reflected = max(0, diff_rad + kSkinCheckShare * inv_d * reflection_delta);
      Out.Store2(frame_at, uint2(f32tof16(min(reflected.r, 60000.0)) | (f32tof16(min(reflected.g, 60000.0)) << 16),
                                 f32tof16(min(reflected.b, 60000.0)) | (f32tof16(1.0) << 16)));
      Out.Store(hit_at, asuint(diff_first_t >= 0.0 ? diff_first_t : 65504.0));
    } else {
      Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
      Out.Store(hit_at, asuint(65504.0));
    }
  }
}

#elif PATH_GLOW

// Pass 3 (R4, docs/plan.md; stage 7 item 6): the glow lights' sample of each pixel the base pass left a start for
// (floor.hlsli's GlowStartAt), in a pass of its own, where a ray the roulette skips saves its share of the rays' cost
// (in the base pass a ray cost its wave's slowest lane: a roulette there saved nothing). The walk and the light's
// direction (glow_lights.hlsli's GlowSample), then a roulette on the light that direction would bring against the
// bake's at the pixel: kept at kGlowKeep times its share of it times the light's learned factor (its visibility to the
// half, over inv_radius in the lamps' copy: glow::Lights::Learn; with the walk's picks a light's rays go as its
// visibility), at least kGlowKeepLeast, and over that chance when kept. The kept sample is traced (GlowMeets); what
// meets its light is added to the pixel's irradiance and taken off its floor fit (GlowFitBits). The counts for the
// learned visibility (glow::Lights::Learn) at the pixels of a 4x4 stride turning a frame: a light's samples through
// its box, those kept and traced, those met.
static const float kGlowKeep = 2.0, kGlowKeepLeast = 1.0 / 16;

// One of a counted pixel's counts (glow_shared.h: 0 through its light's box, 1 kept and traced, 2 met), in its copy.
void GlowSeenAdd(uint light, uint which, uint2 id) {
  const uint copy = ((id.x >> 2) + (id.y >> 2) * 5u) % FF7RT_GLOW_SEEN_STRIPES;  // (its 4x4 block's)
  WorkBuf.InterlockedAdd(kGlowSeenAt + 16 + (copy * FF7RT_GLOW_MAX_LIGHTS + light) * 12 + which * 4, 1u);
}

// A pixel's floor fit (GlowFitBits `bits`, at world point `world`), its glow sample's light `glow` taken off its
// cell's slot (0: none, left out or not met).
void GlowFitFinish(uint bits, float3 world, float3 glow) {
  uint cell_i = 0;
  const bool fits = (bits & 1u) != 0 && any(glow != 0) && FloorIndex(int3(floor(world / kFloorCell)), cell_i);
  const float3 diff = FloorFitSample(0, glow, 1.0);
  FloorFitAdd(fits && all(isfinite(diff)), cell_i, (bits >> 1) & 7u, diff, 0.0, false);
}

[numthreads(8, 8, 1)] void PathGlow(uint3 thread : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 id = thread.xy;
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint2 start = WorkBuf.Load2(GlowStartAt(n_pixels, id.y * rect_size.x + id.x));
  if ((start.y >> 31) == 0) return;
  const uint frame = rays_and_frame >> 16;
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  // The pixel's point and shading normal (SurfaceRaysAt's), its rays' start and the bake's light (the base pass's).
  const float3 surface = SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0)));
  const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
  float3 normal = model == kHair ? to_camera / max(length(to_camera), 1e-3)
                                 : normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  if (dot(normal, to_camera) < 0) normal = -normal;
  const float3 origin = surface + float3(f16tof32(start.x), f16tof32(start.x >> 16), f16tof32(start.y));
  const float bake = f16tof32((start.y >> 16) & 0x7FF0u);  // (its low four bits the floor's fit: GlowFitBits)

  const bool counted = (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x61C8u)));
  uint light;
  float3 dir, glow;
  float t_in, t_out;
  bool met = false;
  if (GlowSample(surface, normal, origin, pre, GlowBoxAt(id, rect_size), state, light, dir, t_in, t_out, glow)) {
    if (counted) GlowSeenAdd(light, 0u, id);
    const float shown = asfloat(LampsIn.Load(FF7RT_GLOW_LIGHTS_AT + light * 64 + 12));  // (its learned factor)
    const float keep =
        bake > 0.0 ? clamp(kGlowKeep * Luminance(glow) * shown / bake, kGlowKeepLeast, 1.0) : 1.0;
    if (GlowRandom(state) < keep) {
      glow /= keep;
      const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;
      met = GlowMeets(FF7RT_GLOW_LIGHTS_AT + light * 64, origin, dir, t_in, t_out, trace_mask);
      if (counted) {
        GlowSeenAdd(light, 1u, id);
        if (met) GlowSeenAdd(light, 2u, id);
      }
      if (met) {
        const float4 was = EnvironmentIrradianceB[pixel];
        EnvironmentIrradianceB[pixel] = float4(min(was.rgb + glow * pre_exposure, 60000.0), was.a);
      }
    }
  }
  GlowFitFinish((start.y >> 16) & 0xFu, surface - pre, met ? glow : 0);
  if (counted) {
    HealthCount(kHealthGlowBright, met && Luminance(glow) > 8 * bake + 1);
    HealthMost(kHealthGlowMost, met ? Luminance(glow) : 0.0);
    HealthSum(kHealthGlowSum, met ? Luminance(glow) : 0.0);
  }
}
#endif
