// SPDX-License-Identifier: MIT
// Included by probes.hlsl for PROBE_PIXEL.

// The RR form of our ambient light ("Every effect as NVIDIA intends", docs/plan.md, stage 6; NVIDIA's Ray
// Reconstruction guide, docs/recon.md): each pixel's own rays a frame, rays_and_frame's low 16 bits of them, cosine-
// weighted round its shading normal (mirrored above the geometric surface) by white noise a pixel, frame and ray
// (surface_rays.hlsli, RayDirectionWhite), GATHER_HITS traced hits and the probes' cascades past them (GatherRay, as the
// screen probes' rays take it), no tile of pixels sharing them and no history: Ray Reconstruction denoises it. With
// cosine-weighted rays a ray's light is a sample of E / pi itself. B = PreExposure x their mean with our marker (the
// composite clone: their rays see the occlusion, so no AO on it), or float4(E / pi, 1) added into Out
// (ACCUMULATE, the tests').
#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#include "indirect/pixel_lists.hlsli"
#if !GATHER_TAG
// A detail pixel (session 58: a palm's leaflets, rivets' rims, a wall's bevelled corner glowed in game; with Ray
// Reconstruction off they did not: RR keeps a rare bright sample where no neighbour shares the pixel's orientation):
// a neighbour's shading normal off its own by more than `normal_cos` allows (0.8: ~37 degrees), or its depth more than
// 5% away (tested directly in reverse-Z without unprojecting neighbours).
bool DetailPixel(uint2 pixel, float device_z, float3 n, float3 to_camera, float normal_cos) {
  const int2 lo = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const int2 hi = lo + int2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy) - 1;
  const float3 v = normalize(to_camera);
  [unroll] for (uint k = 0; k < 4; ++k) {
    const int2 q = clamp(int2(pixel) + int2(k == 0 ? 1 : k == 1 ? -1 : 0, k == 2 ? 1 : k == 3 ? -1 : 0), lo, hi);
    const float z = Depth.Load(int3(q, 0));
    if (!(z > 0)) return true;  // beside the sky
    if (device_z - z > 0.05 * z) return true;  // foreground silhouette only (reverse-Z: don't outline flat background behind poles/characters)
    if (dot(SeenNormal(normalize(GBufferA.Load(int3(q, 0)).xyz * 2 - 1), v), n) < normal_cos) return true;
  }
  return false;
}
#endif
// What the camera sees at a pixel (DynamicSurfaceKind's: 0 the environment, 1 a prop, 2 a character); samples_pitch bit 7
// (tests, hair_kind=1; the hair sparkles of 2026-12-06): a hair pixel (G-buffer B's shading model) where our scene's
// camera ray finds nothing of ours taken as a character's.
uint PixelSurfaceKind(SurfaceRays s) {
  const uint kind = DynamicSurfaceKind(s.surface);
  return kind == 0 && s.hair ? 2u : kind;
}
[numthreads(8, 8, 1)] void PixelLight(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  bool valid = id.x < rect_size.x && id.y < rect_size.y && ProbesWork();
  float device_z = 0;
  if (valid) {
    device_z = Depth.Load(int3(pixel, 0));
    valid = device_z > 0;  // not the sky
  }
#if GATHER_TAG || ACCUMULATE
  if (!valid) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float3 sky = BounceSky();
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  float reach = 0;
#if !GATHER_TAG
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  uint shown = 0;
  if (character_rays > 0 || reach_code > 0) {
    const uint kind = PixelSurfaceKind(s);
    const bool character = characters_only ? kind == 2 : kind != 0;
    const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
    shown = character ? 1 : detail_on && DetailPixel(pixel, device_z, s.normal, to_camera, normal_cos) ? 2 : 0;
    if (shown != 0) {
      if (character_rays > 0) rays = character_rays;
      if (character && reach_code > 0) reach = 25.0 * float(1u << (reach_code - 1));
    }
  }
#endif
#else
  // Game form (NO_REACH=1): classify character & detail pixels and compact them into kPixelListAt for PixelLightExtra
  // (detail from the front, characters from the back) so pass 1 runs pure 1-ray environment warps and pass 2 runs pure
  // 2-ray detail warps and pure 4-ray character warps with zero mixed-ray divergence. rays_and_frame bit 7 (build 54):
  // the characters alone take the characters' form, a prop's pixels the environment's: RR keeps the history of what
  // stands still.
  uint rays = max(rays_and_frame & 0x7Fu, 1u);
  const bool characters_only = (rays_and_frame & 0x80u) != 0;
  const uint frame = rays_and_frame >> 16, character_rays = (rays_and_frame >> 8) & 15u,
             reach_code = (rays_and_frame >> 12) & 7u;
  const bool detail_on = (samples_pitch & 1u) != 0;
  const uint normal_code = (samples_pitch >> 8) & 0xFFu;
  const float normal_cos = normal_code == 0 ? 0.8 : float(normal_code) / 255.0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  const bool split = (character_rays > 1 || reach_code > 0) && (samples_pitch & 2u) == 0;
  uint channel = 0;
  uint shown = 0;
  bool defer = false, fine = false;
  const bool by_model = (out_pitch & kSplitSkin) != 0;
  uint surface_depth = 0;
  SurfaceRays s = (SurfaceRays)0;
  if (valid) {
    if ((diag & 48u) != 0) {
      const float4 theirs = EnvironmentIrradianceB[pixel];
      EnvironmentIrradianceB[pixel] = float4((diag & 32u) != 0 ? float3(0, 0, 0) : theirs.rgb, 2);
      valid = false;
    } else {
      s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
      if (character_rays > 0 || reach_code > 0) {
        const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255.0)) & 15u;
        fine = by_model && FineDiffuse(model);
        const bool actor = by_model && (fine || s.hair);
        // Shared depth reports the actual ray even where skin is missing
        // from the scene. A material hint only selects the diffuse budget.
        const uint kind = actor && (out_pitch & kSharedDepth) == 0 ? 2u : PixelSurfaceKind(s);
        const bool character = actor || (characters_only ? kind == 2 : kind != 0);
        surface_depth = asuint(device_z) | (kind != 0 ? 0x80000000u : 0u);
        const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
        shown = character ? 1 : detail_on && DetailPixel(pixel, device_z, s.normal, to_camera, normal_cos) ? 2 : 0;
        if (character) channel = 1;
        if (split && shown != 0) defer = true;
      }
      if ((samples_pitch & 2u) != 0) {
        const float v = min(500.0 * shown * pre_exposure, 60000);
        EnvironmentIrradianceB[pixel] = float4(v, v, v, 2);
        valid = false;
      }
    }
  }
  // The depth test is repeated at SSR, where the game may bind a different
  // depth texture. Zero covers what the game lights nothing on and all skipped pixels.
  if ((out_pitch & kSharedDepth) != 0 && all(id.xy < rect_size)) {
    const uint hit = kSpecListOffset + kSpecHitOffset * (rect_size.x * rect_size.y);
    Out.Store(hit + (id.y * rect_size.x + id.x) * 4, surface_depth);
  }
  if (split) {
    // No detail pixels with the cache. Hair and clothing take the
    // front of the list, skin and eyes the back. Both use channel 1.
    const bool back = by_model ? fine : channel != 0;
    const bool defer_detail = defer && !back;
    const bool defer_char = defer && back;
    const uint d_lanes = WaveActiveCountBits(defer_detail), d_before = WavePrefixCountBits(defer_detail);
    uint d_base = 0;
    if (WaveIsFirstLane() && d_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt, d_lanes, d_base);
    d_base = WaveReadLaneFirst(d_base);
    if (defer_detail) WorkBuf.Store(kPixelListAt + (d_base + d_before) * 4, id.x | (id.y << 15) | (channel << 30));
    const uint c_lanes = WaveActiveCountBits(defer_char), c_before = WavePrefixCountBits(defer_char);
    uint c_base = 0;
    if (WaveIsFirstLane() && c_lanes > 0) WorkBuf.InterlockedAdd(kPixelListCountAt + 4, c_lanes, c_base);
    c_base = WaveReadLaneFirst(c_base);
    if (defer_char) {
      const uint max_pixels = rect_size.x * rect_size.y;
      WorkBuf.Store(kPixelListAt + (max_pixels - 1u - (c_base + c_before)) * 4,
                         id.x | (id.y << 15) | (1u << 30));
    }
  }
  if (!valid || defer) return;
  const float3 sky = BounceSky();
  const float reach = 0;
#endif
  const float3 ray_origin = SafeRayOrigin(s);
#if ACCUMULATE
  const float emissive_cap = 0;  // (the tests' references have none of what glows)
#else
  const float emissive_cap = 8;  // nits, as path_indirect.hlsl's
#endif
  DayShow(EyeRaise(s.surface, s.normal, DynamicSurfaceKind(s.surface) != 0u, pixel.x * 0x8DA6B343u ^ pixel.y ^ rays_and_frame));
  float3 sum = 0;
  for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
#if GATHER_TAG
    sum += GatherRay(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, reach);
#else
    float first_t;
    float3 first_normal;
    // The first hop: the environment alone, or (details bit 26) the characters and props too, which then shade what
    // they stand on (their contact).
    sum += GatherRayAt(ray_origin, 0, RayDirectionWhite(s, pixel, frame, i), GATHER_HITS, sky, state, first_t,
                       first_normal, (samples_pitch & 0x4000000u) != 0 ? kStatic | kDynamic : kStatic, true, reach,
                       diag & 15u, false, emissive_cap);
#endif
  }
  float3 irradiance = sum / rays;
#if !GATHER_TAG && !ACCUMULATE
  if ((samples_pitch & 2u) != 0) irradiance = 500.0 * shown;
#endif
#if GATHER_TAG
  // The tests' tags (one ray): the light's luminance, the largest term's kind + 4 x its hit, its luminance, the lamp's
  // distance; written, not added.
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(float4(dot(irradiance, float3(0.2126, 0.7152, 0.0722)), float(g_tag_kind + 4 * g_tag_hop),
                               g_tag_value, g_tag_d)));
#elif ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, 1)));
#else
  EnvironmentIrradianceB[pixel] = ShownDiffuse(irradiance * pre_exposure);
#endif
}
