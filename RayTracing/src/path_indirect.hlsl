// Stage 7 Software-SER 3-pass PathIndirect (shared probes root signature; src/probes.cpp):
//   Pass 1 (PATH_INDIRECT_BASE): full-res 1-ray SHaRC environment diffuse + 2-queue warp compaction
//     ([0..n_pixels) glossy/metallic specular; [n_pixels..2*n_pixels) character diffuse).
//   Pass 2a (PATH_INDIRECT_SPEC): compacted glossy/metallic specular (exact GGX VNDF + direct sun/RIS lamps +
//     DDGI far-field + 2nd-bounce metallic continuation + fractional sky handoff to Composite).
//   Pass 2b (PATH_INDIRECT_CHAR): compacted character diffuse (2-4 stratified rays + bake floor + rough-spec reuse).
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"

#ifndef GATHER_HITS
#define GATHER_HITS 1
#endif
#include "floor.hlsli"
#include "game_surface.hlsli"

// Calibrated bake-floor gains: FloorAt is only added on open rays (first_t < 0 || first_t > 100 cm), so crevices,
// corners, and contact shadows always keep 100% dark path-traced occlusion while open indoor rooms stay faithfully
// exposed to the game's art direction and auto-exposure target.
static const float kEnvFloorGain = 0.85;
static const float kCharFloorGain = 0.95;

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

// Pass 1 of Software-SER PathIndirect: ultra-lean full-resolution environment diffuse pass (~34 KB DXIL, 5 TraceRayInline
// sites, 0 groupshared, 0 barriers -> maximum SM occupancy). Every pixel traces its own spatially independent white-noise
// SHaRC ray (exact textbook DLSS-RR input with zero spatial correlation and zero firefly clusters), while compacting
// ALL glossy/metallic specular pixels (env + characters -> counts.x, [0..n_pixels)) and character diffuse pixels
// (counts.y, [n_pixels..2*n_pixels)).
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
  const uint frame_at = 288u + n_pixels * 4u + idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + idx * 4u;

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
  bool need_spec = false;
  bool reuse_rough_spec = false;
  float roughness = 1.0;

  if (valid) {
    s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
    const float4 gb = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(gb.a * 255.0)) & 15u;
    const float metallic = model == kGameEye ? 0.0 : gb.r;
    roughness = max(0.04, GameRoughness(gb.b, model));
    const bool is_skin = model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile || model == 2u;
    // Hair, eye, and skin shading models belong exclusively to characters (not MSM_Subsurface=2 foliage/curtains).
    const bool is_char_model =
        model == kGameHair || model == kGameEye || model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile;
    kind = is_char_model ? 2u : DynamicSurfaceKind(s.surface);
    is_metal = model != kGameHair && model != 0u && !is_skin && metallic >= 0.99;
    need_diff = !is_metal;
    const float glossy_cut = quality == 0u ? 0.20 : quality == 1u ? 0.35 : 0.45;
    need_spec = model != kGameHair && model != 0u && !is_skin && (metallic >= 0.10 || roughness < glossy_cut);
    reuse_rough_spec = !need_spec && model != kGameHair && model != 0u;
  }

  // Software-SER 2-queue compaction (1 atomic per warp per queue; all 32 lanes participate uniformly):
  // [0..n_pixels) = ALL glossy/metallic specular (env + characters, counts.x);
  // [n_pixels..2*n_pixels) = character diffuse (counts.y). Zero write-write overlap between passes.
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

    const uint c_lanes = WaveActiveCountBits(defer_char), c_before = WavePrefixCountBits(defer_char);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (defer_char) WorkBuf.Store(kPixelListAt + (n_pixels + c_base + c_before) * 4, packed_char);
  }

  if (!valid || is_char || !need_diff) return;

  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float diff_em_cap = emissive_on ? 8.0 : 0.0;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  float diff_first_t = -1.0;
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 direction = RayDirectionWhite(s, pixel, frame, 0u);
  const float3 diff_rad =
      GatherRaySharcFast(ray_origin, direction, sky, state, diff_first_t, trace_mask, true, diff_em_cap, false);
  const float open = (diff_first_t < 0.0 || diff_first_t > kFloorOcclusion) ? 1.0 : 0.0;

  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 irradiance = diff_rad;
  if (floor_on) {
    uint cell_i;
    if (!g_first_dynamic && kind == 0u && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u) &&
        pre_exposure > 0.0) {
      const float4 bake = EnvironmentIrradianceB[pixel];
      if (bake.a != 0.0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
        const float3 diff = clamp(bake.rgb / pre_exposure - diff_rad, -kFloorClamp, kFloorClamp);
        if (all(isfinite(diff))) {
          const int3 q = int3(round(diff * kFloorScale));
          const uint at = FloorSumsAt(cell_i, 0u);
          WorkBuf.InterlockedAdd(at, asuint(q.x));
          WorkBuf.InterlockedAdd(at + 4, asuint(q.y));
          WorkBuf.InterlockedAdd(at + 8, asuint(q.z));
          WorkBuf.InterlockedAdd(at + 12, 1u);
          WorkBuf.InterlockedAdd(at + 16, uint(round(open * 256.0)));
        }
      }
    }
    irradiance += FloorAt(world, 0u) * (open * kEnvFloorGain);
  }
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);

  if (!need_spec) {
    if (reuse_rough_spec) {
      const bool spec_sky = sky_to_composite && diff_first_t < 0.0;
      const float3 spec_rgb = spec_sky ? 0 : diff_rad;
      const float w_out = spec_sky ? -1.0 : 1.0;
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
  const uint frame_at = 288u + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 ga = GBufferA.Load(int3(pixel, 0));
  const float4 gb = GBufferB.Load(int3(pixel, 0));
  const uint model = uint(round(gb.a * 255.0)) & 15u;
  const float metallic = model == kGameEye ? 0.0 : gb.r;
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
  float3 t, b;
  Basis(s.normal, t, b);
  const float3 v_local = float3(dot(v, t), dot(v, b), nov);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x7A21u)));

  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float3 ray_origin = SafeRayOrigin(s);
  const float emissive_cap = PathEmissiveCap(emissive_on, model, emissive_code, alpha, is_char);
  const uint s_rays = (is_char && (metallic >= 0.20 || roughness < 0.35)) ? 2u : 1u;

  float3 sum_rgb = 0;
  float sum_w = 0;
  float sky_w = 0;
  float hit_sum = 0;
  float hit_w = 0;
  [loop] for (uint sr_i = 0u; sr_i < s_rays; ++sr_i) {
    const float3 h_local = SampleGgxVndf(v_local, alpha, float2(Random(state), Random(state)));
    const float3 h = normalize(h_local.x * t + h_local.y * b + h_local.z * s.normal);
    const float voh = dot(v, h);
    const float3 l = 2.0 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0.0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      if (w > 0.0) {
        sum_w += w;
        if (dot(l, s.geometric) > 0.0) {
          float first_t = -1.0;
          const float3 s_rad =
              GatherRayDirectSpec(ray_origin, l, sky, state, first_t, trace_mask, !sky_to_composite, emissive_cap);
          sum_rgb += w * s_rad;
          if (first_t >= 0.0) {
            hit_sum += w * first_t;
            hit_w += w;
          } else if (sky_to_composite) {
            sky_w += w;
          }
        } else {
          hit_w += w;
        }
      }
    }
  }
  const float3 rad = sum_w > 0.0 ? (sum_rgb / sum_w) : 0;
  const float sky_f = (sky_to_composite && sum_w > 0.0) ? saturate(sky_w / sum_w) : 0.0;
  const float hit = hit_w > 0.0 ? (hit_sum / hit_w) : 65504.0;
  const float w_out = sum_w > 0.0 ? (sky_f > 0.0 ? -(2.0 + sky_f) : 1.0) : 0.0;
  const uint2 sample = uint2(f32tof16(min(rad.r, 60000.0)) | (f32tof16(min(rad.g, 60000.0)) << 16),
                             f32tof16(min(rad.b, 60000.0)) | (f32tof16(w_out) << 16));
  Out.Store2(frame_at, sample);
  // A character's glossy part, for the hold at the composite (reflections.hlsl, ReflectHold: while the part moves on
  // its own its reflection is the mean of its neighbours' over the last frames): the hit distance's sign marks it (the
  // resolve takes it off), and its sample is kept a second time where that pass's neighbours read it (TracedAt
  // there). Not the eyes: a mean over a patch and a quarter second is no catchlight.
  const bool held = is_char && model != kGameEye;
  if (held) Out.Store2(288u + n_pixels * 12u + p_idx * 8u, sample);
  Out.Store(hit_at, asuint(hit) | (held ? 0x80000000u : 0u));
  if (is_metal) {
    const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float open = (hit_w == 0.0 || hit > kFloorOcclusion) ? 1.0 : 0.0;
    const float3 irradiance = floor_on ? FloorAt(world, is_char ? 1u : 0u) * (open * (is_char ? kCharFloorGain : kEnvFloorGain)) : 0;
    EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);
  }
}

#elif PATH_INDIRECT_CHAR

// Pass 2b of Software-SER PathIndirect: ultra-lean compacted character diffuse pass (~30 KB DXIL, 2 traces).
// Full-rate 2-ray face/skin/cloth diffuse (100 cm DDGI far-field) + rough-spec reuse for non-glossy pixels;
// glossy/metallic character specular (Cloud's sword & armor) runs in parallel in PathIndirectSpec with zero overlap.
[numthreads(64, 1, 1)] void PathIndirectChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint n_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64u + lane;
  const uint count = min(WorkBuf.Load(kPixelListCountAt + 4u), n_pixels);
  if (idx >= count) return;

  const uint packed = WorkBuf.Load(kPixelListAt + (n_pixels + idx) * 4u);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const bool has_spec = (packed & 0x40000000u) != 0u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const uint p_idx = id.y * rect_size.x + id.x;
  const uint frame_at = 288u + n_pixels * 4u + p_idx * 8u;
  const uint hit_at = 288u + n_pixels * 44u + p_idx * 4u;

  const float device_z = Depth.Load(int3(pixel, 0));
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;

  const uint frame = rays_and_frame >> 16;
  const uint quality = (rays_and_frame >> 4) & 3u;
  const bool floor_on = (rays_and_frame & 0x8000u) != 0;
  const bool emissive_on = (rays_and_frame & 0x4000u) != 0;
  const uint trace_mask = (samples_pitch & 0x4000000u) != 0 ? (kStatic | kDynamic) : kStatic;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x9E37u)));
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 world = s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;

  // Tests (the add-on's g_pt_debug): 2 no traced light, 16 eight rays, 256 each pixel's own stratified directions (no
  // net over the pixels).
  // A subsurface pixel (skin, eyes) takes 2, 4 or 8 times the rays (samples_pitch's bits 16-17, probes.cpp's
  // SubsurfaceRaysShift): the game's subsurface pass blurs its light before Ray Reconstruction sees it, and noise
  // blurred into blotches is cleaned by history alone, of which a camera cut's first frames have none.
  const uint test_bits = samples_pitch & 0xFFFFu;
  const bool subsurface = model == kGamePreintegratedSkin || model == kGameSubsurfaceProfile || model == kGameEye;
  const uint d_rays = ((test_bits & 16u) != 0 ? 8u : (quality >= 2u ? 4u : 2u)) << (subsurface ? (samples_pitch >> 16) & 3u : 0u);
  const bool net = (test_bits & 256u) == 0;
  float3 diff_rad = 0;
  float diff_first_t = -1.0;
  float open_sum = 0.0;
  const float diff_em_cap = emissive_on ? 5.0 : 0.0;
  [loop] for (uint r = 0u; r < d_rays; ++r) {
    float first_t = -1.0;
    const float3 direction = net ? RayDirectionNet(s, pixel, frame, r, firstbithigh(d_rays))
                                 : RayDirectionStratified(s, pixel, frame, r, d_rays);
    const float3 rad = GatherRaySharcFast(ray_origin, direction, sky, state, first_t, trace_mask, true, diff_em_cap,
                                          false, 100.0);
    diff_rad += rad;
    open_sum += (first_t < 0.0 || first_t > kFloorOcclusion) ? 1.0 : 0.0;
    if (r == 0u) diff_first_t = first_t;
  }
  const float inv_d = 1.0 / float(d_rays);
  diff_rad *= inv_d;
  const float open = open_sum * inv_d;
  float3 irradiance = diff_rad;
  if (floor_on) {
    const float4 bake = EnvironmentIrradianceB[pixel];
    uint cell_i;
    if (!g_first_dynamic && (id.x & 3u) == (frame & 3u) && (id.y & 3u) == ((frame >> 2) & 3u) && bake.a != 0.0 &&
        pre_exposure > 0.0 && FloorIndex(int3(floor(world / kFloorCell)), cell_i)) {
      const float3 diff = clamp(bake.rgb / pre_exposure - diff_rad, -kFloorClamp, kFloorClamp);
      if (all(isfinite(diff))) {
        const int3 q = int3(round(diff * kFloorScale));
        const uint at = FloorSumsAt(cell_i, 1u);
        WorkBuf.InterlockedAdd(at, asuint(q.x));
        WorkBuf.InterlockedAdd(at + 4, asuint(q.y));
        WorkBuf.InterlockedAdd(at + 8, asuint(q.z));
        WorkBuf.InterlockedAdd(at + 12, 1u);
        WorkBuf.InterlockedAdd(at + 16, uint(round(open * 256.0)));
      }
    }
    irradiance += FloorAt(world, 1u) * (open * kCharFloorGain);
  }
  if ((test_bits & 2u) != 0) irradiance = 0;
  EnvironmentIrradianceB[pixel] = float4(min(irradiance * pre_exposure, 60000.0), 2.0);

  if (!has_spec) {
    if (model != kGameHair && model != 0u) {
      Out.Store2(frame_at, uint2(f32tof16(min(diff_rad.r, 60000.0)) | (f32tof16(min(diff_rad.g, 60000.0)) << 16),
                                 f32tof16(min(diff_rad.b, 60000.0)) | (f32tof16(1.0) << 16)));
      Out.Store(hit_at, asuint(diff_first_t >= 0.0 ? diff_first_t : 65504.0));
    } else {
      Out.Store2(frame_at, uint2(0u, f32tof16(1.0) << 16));
      Out.Store(hit_at, asuint(65504.0));
    }
  }
}

#endif
