// Ray-traced local-light shadows (point and spot lights): per pixel inside a local light's volume, one shadow ray
// from the scene depth's surface point toward the light (DeferredLightUniforms at b2, read straight from the game's
// draw) against our TLAS (`kCasters`, masked foliage tested via alpha.hlsli).
//   - Soft area-light penumbras (RR form, `local_flags & 1`): samples a random point on the light's SourceRadius disc
//     (and SourceLength capsule segment if > 0) with per-pixel, per-frame, per-light white noise for DLSS-RR.
//   - Instant early-out (zero rays) for sky, outside the light's radius (1 / InvRadius), inside SourceRadius, outside
//     the spot cone (SpotAngles.x), and back-facing non-SSS/hair/eye/foliage surfaces (honouring SourceRadius horizon
//     wrap).
// Four forms sharing LocalVisibility:
//   Visibility (cs_6_5, 8x8):        offline test form writing uint visibility to Out (255 visible, 0 shadowed,
//                                    2 facing away, 3 sky, 4 outside light volume). DETAIL=1: the test's diagnosis,
//                                    128 bytes a pixel to Detail (u1): the shadow ray's committed hit (instance
//                                    index, instance ID, geometry, primitive; its distance and translated world
//                                    position), then a camera ray's against every instance (how much further our
//                                    scene's surface is than the game's depth, its instance index) and the surface's
//                                    N.L, then the shadow ray's origin (translated world) and whether it hit a
//                                    triangle's front, then the ray's 4 nearest hits in order (instance index << 16 |
//                                    geometry, primitive, distance; ~0 past the last), to tell what else blocks it.
//                                    A pixel that needs no ray keeps no hit, no camera ray (1e9, ~0) and side 2.
//   Reference (cs_6_5, 8x8):         offline reference (tests/local_shadow_test.cpp, check 2): `ref_samples` rays to
//                                    the light's source per pixel (local_frame, local_frame + 1, ...), the visible
//                                    count to Out's first plane, the lamp's unshadowed light at the pixel (LampLight,
//                                    as lamps.hlsli lights a hit) to its second.
//   DirectLight (cs_6_5, DIRECT=1): stage 7's direct light offline (docs/plan.md, build 66; tests/local_shadow_test.cpp
//                                    --direct): the lamp's radiance at the pixel as the game's light shader computes
//                                    it (direct_light.hlsli; G-buffer C, D, E, the AO, the thin-film table, the light
//                                    texture and the game's attenuation at t7-t13), added into Out's four planes:
//                                    unshadowed diffuse and specular, through `box_min_x` of our rays to its source,
//                                    and through the game's own shadow.
//   LocalShadowPS (PIXEL=1, ps_6_5): Tier 1 game form (shadowed local lights): draws into the game's full-res
//                                    LightAttenuationTexture (scissored to the light's projected CullSphere), writing
//                                    (1, 1, vis, vis) with full RGBA write mask so shader5101's `.x * .z == vis`.
//                                    Discards when Fit != 0 so the game's shadow map stays.
//   LocalCompositePS (COMPOSITE=1):  Tier 2 game form (unshadowed local lights): reads the game's own light draw
//                                    captured in LocalRows (t8, packed half4 rows over [box_min, box_min + box_size)),
//                                    discards immediately where rgba == 0 (zero rays on unlit/culled/other-deck
//                                    pixels), traces one soft shadow ray where lit, and additively blends onto
//                                    SceneColor (preserving unshadowed rgba when Fit != 0).
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5 (hair: strand tangent)
Texture2D<float4> GBufferB : register(t2);    // alpha: shading model in low 4 bits
RaytracingAccelerationStructure Scene : register(t3);
#if DIRECT
Texture2D<float4> GBufferC : register(t7);    // base colour, an sRGB view (linear when loaded); alpha the material's AO
Texture2D<float4> GBufferD : register(t8);    // the shading model's own data (thin film, the omni part, the eye's...)
Texture2D<float4> GBufferE : register(t9);    // the eye's iris normal; wetness in alpha's high nibble
Texture2D<float> ScreenSpaceAO : register(t10);
Texture2D<float4> ThinFilmTable : register(t11);    // the View's, 32 x 32
Texture2D<float4> LightTexture : register(t12);     // a textured lamp's (165072) lat-long image, mip 0
Texture2D<float4> Attenuation : register(t13);      // the game's LightAttenuationTexture for this lamp (its shadow)
#endif
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
#if COMPOSITE
ByteAddressBuffer LocalRows : register(t8);   // sub-rect copy of scratch R16G16B16A16_FLOAT RT (8 bytes/pixel)
#endif
#if PIXEL || COMPOSITE
RWByteAddressBuffer Fit : register(u3);       // scene_fit.hlsl's verdict: word 0 == 0 when our scene fits the view
#else
RWByteAddressBuffer Out : register(u0);
#if DETAIL
RWByteAddressBuffer Detail : register(u1);  // the test's diagnosis: 128 bytes a pixel (Visibility above)
#endif
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Light : register(b2) {                // the game's DeferredLightUniforms (112 bytes)
  float4 LightRows[7];
};
cbuffer Constants : register(b0, space99) {
  float normal_bias;       // [0] cm
  float normal_scale;      // [1] per cm of distance from camera
  float light_bias;        // [2] cm
  float hair_bias;         // [3] cm, toward the light
  uint out_pitch;          // [4] compute: pixels/row in Out; COMPOSITE: row pitch in bytes of LocalRows
  uint alpha_records;      // [5] alpha.hlsli limits
  uint alpha_uv_slots;     // [6]
  uint alpha_mask_slots;   // [7]
  uint local_flags;        // [8] bit 0: RR soft area-light disc/capsule sampling; bit 1: rays stopped `clearance`
                           //     short of the source sphere, as the GI's lamps (lamps.hlsli; offline reference only)
  uint local_frame;        // [9] View_StateFrameIndex for white noise
  float clearance;         // [10] cm stopped short of the light's source point (avoids fixture self-shadowing)
  uint box_min_x;          // [11] COMPOSITE: sub-rect left (pixels); Reference: the rays a pixel
  uint box_min_y;          // [12] COMPOSITE: sub-rect top (pixels)
  uint box_size_x;         // [13] COMPOSITE: sub-rect width (pixels)
  uint box_size_y;         // [14] COMPOSITE: sub-rect height (pixels)
};

#include "alpha.hlsli"
#include "scene_rays.hlsli"

static const uint kVisible = 255, kShadowed = 0, kFacingAway = 2, kSky = 3, kOutside = 4;
static const uint kCasters = 0x01;
#if DETAIL
static uint4 g_detail[8];  // LocalVisibility's diagnosis for Visibility (one pixel a thread)
#endif
static const uint kSubsurface = 2, kPreintegratedSkin = 3, kSubsurfaceProfile = 5, kTwoSidedFoliage = 6, kHair = 7,
                  kEye = 9;

uint LocalHash(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

uint ShadingModel(uint2 pixel) {
  return uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
}

// Picks a point on the light's area source (disc of SourceRadius + segment of SourceLength along Tangent) using
// independent per-pixel, per-frame, per-light white noise when the RR soft-shadow flag is set.
float3 SampleLightTarget(uint2 pixel, uint frame, float3 light_pos, float3 l_dir, float d, float source_radius,
                         float source_length, float stop) {
  if ((local_flags & 1u) == 0 || (!(source_radius > 0) && !(source_length > 0))) return light_pos;
  // Quantize world position to 1 cm so static overlapping lights have decorrelated noise across pixels/lights.
  const uint lseed = LocalHash(asuint(int(round(LightRows[1].x))) * 0x9E3779B1u ^
                               LocalHash(asuint(int(round(LightRows[1].y))) * 0x85EBCA77u ^
                                         asuint(int(round(LightRows[1].z)))));
  uint h = LocalHash(pixel.x * 0x8DA6B343u ^
                     LocalHash(pixel.y * 0xD8163841u ^ LocalHash(frame * 0xCB1AB31Fu ^ lseed ^ 0x3C6Eu)));
  float3 target = light_pos;
  if (source_length > 0) {
    const float3 tan_raw = LightRows[4].xyz;
    const float tan_len2 = dot(tan_raw, tan_raw);
    if (tan_len2 > 1e-6) {
      const float w = float(h >> 8) * (1.0 / 16777216.0) - 0.5;
      target += (tan_raw * rsqrt(tan_len2)) * (w * source_length);
      h = LocalHash(h);
    }
  }
  if (source_radius > 0) {
    const float u = float(h >> 8) * (1.0 / 16777216.0);
    const float v = float(LocalHash(h) >> 8) * (1.0 / 16777216.0);
    // Clamp effective disc radius so samples stay well clear of the shaded surface.
    const float eff_r = min(source_radius, max(0.0, d - stop) * 0.5);
    if (eff_r > 0) {
      const float3 t = normalize(abs(l_dir.z) < 0.999 ? cross(l_dir, float3(0, 0, 1)) : cross(l_dir, float3(1, 0, 0)));
      const float3 b = cross(l_dir, t);
      const float r = sqrt(u) * eff_r, a = 6.2831853 * v;
      target += r * (cos(a) * t + sin(a) * b);
    }
  }
  return target;
}

uint LocalVisibility(uint2 pixel, bool force_facing, uint frame) {
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return kSky;
  const float inv_radius = LightRows[1].w;
  if (!(inv_radius > 0)) return kOutside;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 light_pos = LightRows[1].xyz + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 to_light = light_pos - surface;
  const float d2 = dot(to_light, to_light);
  if (!(d2 * inv_radius * inv_radius < 1.0) || !(d2 > 1e-4)) return kOutside;
  const float d = sqrt(d2);
  const float3 l_dir = to_light / d;
  const float source_radius = max(0.0, LightRows[6].x);
  const float source_length = max(0.0, LightRows[6].y);
  if (d <= source_radius) return kVisible;
  const float spot_cos = LightRows[5].x;
  if (spot_cos > -2.0) {
    const float3 axis_raw = LightRows[3].xyz;
    const float axis_len2 = dot(axis_raw, axis_raw);
    if (axis_len2 > 1e-6) {
      const float3 axis = axis_raw * rsqrt(axis_len2);
      if (dot(l_dir, axis) <= spot_cos) return kOutside;
    }
  }
  const float cam_dist = length(surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  const uint model = ShadingModel(pixel);
  float3 origin;
  if (model == kHair) {
    origin = surface + l_dir * (hair_bias + normal_scale * cam_dist);
  } else {
    const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
    const float facing = dot(normal, l_dir);
    const float sin_a = saturate(source_radius / max(d, 1.0));
    const bool lit_behind = model == kSubsurface || model == kPreintegratedSkin || model == kSubsurfaceProfile ||
                            model == kEye || model == kTwoSidedFoliage;
    if (!force_facing && facing <= -sin_a && !lit_behind) return kFacingAway;
    const float side = model == kTwoSidedFoliage && facing < 0 ? -1 : 1;
    origin = surface + normal * (side * (normal_bias + normal_scale * cam_dist)) + l_dir * light_bias;
  }
  // Stop at least 1.2 * SourceRadius short of the target point (the front of the emissive sphere/housing) so disc
  // samples on lights mounted flush against a ceiling or inside a fixture do not self-shadow open lit floors.
  const float stop = (local_flags & 2u) != 0 ? source_radius + max(0.0, clearance)
                                             : max(max(0.0, clearance), source_radius * 1.2);
  const float3 target = SampleLightTarget(pixel, frame, light_pos, l_dir, d, source_radius, source_length, stop);
  const float3 to_target = target - origin;
  const float target_d = length(to_target);
  const float tmax = target_d - stop;
  if (!(tmax > 0)) return kVisible;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = to_target / target_d;
  ray.TMin = 0;
  ray.TMax = tmax;
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, kCasters);
#if DETAIL
  if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
    const float t = query.CommittedRayT();
    g_detail[0] = uint4(query.CommittedInstanceIndex(), query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                        query.CommittedPrimitiveIndex());
    g_detail[1] = uint4(asuint(t), asuint(ray.Origin + ray.Direction * t));
    g_detail[3] = uint4(asuint(ray.Origin), query.CommittedTriangleFrontFace() ? 1u : 0u);
  }
  {
    // Everything along the ray, nearest first: each next hit past the one before.
    uint hits[12] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
    RayDesc next = ray;
    [loop] for (uint k = 0; k < 4; ++k) {
      RayQuery<RAY_FLAG_NONE> nearest;
      TraceScene(nearest, next, kCasters);
      if (nearest.CommittedStatus() != COMMITTED_TRIANGLE_HIT) break;
      hits[k * 3] = nearest.CommittedInstanceIndex() << 16 | (nearest.CommittedGeometryIndex() & 0xFFFFu);
      hits[k * 3 + 1] = nearest.CommittedPrimitiveIndex();
      hits[k * 3 + 2] = asuint(nearest.CommittedRayT());
      next.TMin = nearest.CommittedRayT() + 0.05;
    }
    [unroll] for (uint k = 0; k < 3; ++k)
      g_detail[4 + k] = uint4(hits[k * 4], hits[k * 4 + 1], hits[k * 4 + 2], hits[k * 4 + 3]);
  }
  {
    // Our scene's surface along the camera's ray through the pixel, against the game's.
    const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float game_t = length(surface - eye);
    RayDesc camera;
    camera.Origin = eye;
    camera.Direction = (surface - eye) / game_t;
    camera.TMin = 0;
    camera.TMax = game_t + 100;
    RayQuery<RAY_FLAG_NONE> seen;
    TraceScene(seen, camera, 0xFFu);
    const bool hit = seen.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
    g_detail[2] = uint4(asuint(hit ? seen.CommittedRayT() - game_t : 1e9), hit ? seen.CommittedInstanceIndex() : ~0u,
                        asuint(dot(normal, l_dir)), 0);
  }
#endif
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? kShadowed : kVisible;
}

#if PIXEL

float4 LocalShadowPS(float4 position : SV_Position) : SV_Target {
  if (Fit.Load(0) != 0) discard;
  const uint v = LocalVisibility(uint2(position.xy), false, local_frame);
  const float vis = (v == kShadowed || v == kFacingAway) ? 0.0 : 1.0;
  // Write (1, 1, vis, vis) with RGBA mask so shader5101's `.x * .z == vis` cleanly replaces both static and dynamic
  // game shadow channels inside the light's scissor box.
  return float4(1.0, 1.0, vis, vis);
}

#elif COMPOSITE

float4 LocalCompositePS(float4 position : SV_Position) : SV_Target {
  // Never execute `discard` before TraceRayInline: divergent helper lanes inside a 2x2 quad hang DXR 1.1 RayQuery
  // on NVIDIA drivers. Skip tracing via normal control flow and discard once at the end.
  const uint2 pixel = uint2(position.xy);
  float4 rgba = float4(0, 0, 0, 0);
  bool keep = false;
  if (pixel.x >= box_min_x && pixel.y >= box_min_y) {
    const uint2 rel = pixel - uint2(box_min_x, box_min_y);
    if (rel.x < box_size_x && rel.y < box_size_y) {
      const uint2 raw = LocalRows.Load2(rel.y * out_pitch + rel.x * 8);
      rgba = float4(f16tof32(raw.x & 0xFFFFu), f16tof32(raw.x >> 16), f16tof32(raw.y & 0xFFFFu),
                    f16tof32(raw.y >> 16));
      if (rgba.r > 0 || rgba.g > 0 || rgba.b > 0 || rgba.a > 0)
        keep = Fit.Load(0) != 0 || LocalVisibility(pixel, true, local_frame) != kShadowed;
    }
  }
  if (!keep) discard;
  return rgba;
}

#else

[numthreads(8, 8, 1)] void Visibility(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
#if DETAIL
  g_detail[0] = uint4(0xFFFFFFFFu, 0, 0, 0);
  g_detail[1] = 0;
  g_detail[2] = uint4(asuint(1e9), 0xFFFFFFFFu, 0, 0);
  g_detail[3] = uint4(0, 0, 0, 2);
  [unroll] for (uint k = 4; k < 8; ++k) g_detail[k] = ~0u;
#endif
  Out.Store((id.y * out_pitch + id.x) * 4, LocalVisibility(pixel, false, local_frame));
#if DETAIL
  for (uint k = 0; k < 8; ++k) Detail.Store4((id.y * out_pitch + id.x) * 128 + k * 16, g_detail[k]);
#endif
}

// The light's unshadowed light at the pixel's surface, luminance, as lamps.hlsli's LampsOverPi lights a hit (x pi): its
// window, spot and the source sphere's horizon; 0 outside its reach or facing away.
float LampLight(uint2 pixel) {
  const float device_z = Depth.Load(int3(pixel, 0));
  const float inv_radius = LightRows[1].w;
  if (!(device_z > 0) || !(inv_radius > 0)) return 0;
  const float3 to = LightRows[1].xyz + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz - SurfaceAt(int2(pixel), device_z);
  const float d2 = dot(to, to);
  const float x = d2 * inv_radius * inv_radius;
  const float source_radius = max(0.0, LightRows[6].x);
  if (!(x < 1) || d2 < source_radius * source_radius || !(d2 > 1e-4)) return 0;
  float window = saturate(1 - x * x);
  window *= window;
  const float3 l = to * rsqrt(d2);
  float spot = 1;
  if (LightRows[5].x > -2) {
    const float3 axis_raw = LightRows[3].xyz;
    spot = saturate((dot(l, axis_raw * rsqrt(max(dot(axis_raw, axis_raw), 1e-12))) - LightRows[5].x) * LightRows[5].y);
    spot *= spot;
  }
  float nol = ShadingModel(pixel) == kHair ? 1 : dot(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), l);
  if (source_radius > 0) {
    const float sin_a = sqrt(saturate(source_radius * source_radius / max(1.0, d2)));
    if (sin_a > max(1e-5, nol)) {
      const float wrap = max(-sin_a, nol) + sin_a;
      nol = wrap * wrap * 0.25 / sin_a;
    }
  }
  if (!(nol > 0)) return 0;
  return dot(LightRows[2].xyz, float3(0.2126, 0.7152, 0.0722)) * (window * spot * nol / max(1.0, d2));
}

#if DIRECT
// A bilinear sample of a w x h texture's mip 0 at uv by its texels (as the numpy's, tools/direct_light.py): v clamped,
// u clamped or wrapped.
float4 DirectBilinear(Texture2D<float4> t, uint2 size, float2 uv, bool wrap_u) {
  float x = uv.x * size.x - 0.5;
  const float y = clamp(uv.y * size.y - 0.5, 0.0, size.y - 1.0);
  if (!wrap_u) x = clamp(x, 0.0, size.x - 1.0);
  const float fx = x - floor(x), fy = y - floor(y);
  int x0 = int(floor(x)), x1 = x0 + 1;
  const int y0 = int(floor(y)), y1 = min(y0 + 1, int(size.y) - 1);
  if (wrap_u) {
    x0 = ((x0 % int(size.x)) + int(size.x)) % int(size.x);
    x1 = ((x1 % int(size.x)) + int(size.x)) % int(size.x);
  } else {
    x1 = min(x1, int(size.x) - 1);
  }
  const float4 top = lerp(t.Load(int3(x0, y0, 0)), t.Load(int3(x1, y0, 0)), fx);
  return lerp(top, lerp(t.Load(int3(x0, y1, 0)), t.Load(int3(x1, y1, 0)), fx), fy);
}
float3 GameThinFilm(float2 uv) {
  uint w, h;
  ThinFilmTable.GetDimensions(w, h);
  return DirectBilinear(ThinFilmTable, uint2(w, h), uv, false).rgb;
}

#include "direct_light.hlsli"

// Accumulates one lamp's light into Out's four planes of float4 a pixel (out_pitch x the view's height each): the
// diffuse (with the part lit from every direction) and the specular, unshadowed (when box_min_y & 1); the light
// through `box_min_x` of our rays to its source, the visible share times box_size_x's float (a dispatch's weight); and
// the light with the game's attenuation as its shadow (when box_min_y & 4). box_min_y & 2: the lamp's light texture;
// box_min_y & 8: the light is the sun (GameSunRadiance), unshadowed, into planes 0 and 1.
[numthreads(8, 8, 1)] void DirectLight(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  const int3 at3 = int3(pixel, 0);
  const GameSurface s = MakeGameSurface(GBufferA.Load(at3), GBufferB.Load(at3), GBufferC.Load(at3), GBufferD.Load(at3),
                                        GBufferE.Load(at3), v, ScreenSpaceAO.Load(at3), 0.0, 1.0);
  float4 rows[7];
  [unroll] for (uint k = 0; k < 7; ++k) rows[k] = LightRows[k];
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 diffuse, specular, l;
  if (box_min_y & 8u) {  // the sun, unshadowed (planes 0 and 1 only)
    GameSunRadiance(s, rows, 1.0, diffuse, specular);
    const uint at = (id.y * out_pitch + id.x) * 16, plane = out_pitch * rect_size.y * 16;
    Out.Store3(at, asuint(asfloat(Out.Load3(at)) + diffuse));
    Out.Store3(plane + at, asuint(asfloat(Out.Load3(plane + at)) + specular));
    return;
  }
  GameLampRadiance(s, surface, pre, rows, 1.0, diffuse, specular, l);
  float3 tint = 1;
  if (box_min_y & 2u) {
    uint w, h;
    LightTexture.GetDimensions(w, h);
    tint = DirectBilinear(LightTexture, uint2(w, h), GameLightTextureUv(rows, l), true).rgb;
  }
  diffuse *= tint;
  specular *= tint;
  const float3 light = diffuse + specular;
  if (!any(light > 0)) return;
  const uint plane = out_pitch * rect_size.y, at = id.y * out_pitch + id.x;
  const uint4 offsets = uint4(at, plane + at, 2 * plane + at, 3 * plane + at) * 16;
  if (box_min_y & 1u) {
    Out.Store3(offsets.x, asuint(asfloat(Out.Load3(offsets.x)) + diffuse));
    Out.Store3(offsets.y, asuint(asfloat(Out.Load3(offsets.y)) + specular));
  }
  if (box_min_x > 0) {
    uint visible = 0;
    for (uint r = 0; r < box_min_x; ++r) visible += LocalVisibility(pixel, false, local_frame + r) == kVisible ? 1 : 0;
    const float weight = asfloat(box_size_x) * float(visible) / float(box_min_x);
    Out.Store3(offsets.z, asuint(asfloat(Out.Load3(offsets.z)) + light * weight));
  }
  if (box_min_y & 4u) {
    const float4 la = Attenuation.Load(at3);
    const float shadow = (asuint(rows[0].z) & 0x20000u) != 0 ? la.x * la.z : 1.0;
    float3 d2, s2, l2;
    GameLampRadiance(s, surface, pre, rows, shadow, d2, s2, l2);
    Out.Store3(offsets.w, asuint(asfloat(Out.Load3(offsets.w)) + (d2 + s2) * tint));
  }
}

// The GPU's sRGB decode as DirectLight reads G-buffer C (t7 a 256 x 1 texture of the bytes 0-255): a float a byte to
// Out. It is not the formula's: up to a few tenths of a percent apart at some bytes (tools/direct_light.py --hlsl).
[numthreads(8, 8, 1)] void SrgbTable(uint3 id : SV_DispatchThreadID) {
  if (id.y == 0 && id.x < 256) Out.Store(id.x * 4, asuint(GBufferC.Load(int3(id.x, 0, 0)).g));
}
#endif

[numthreads(8, 8, 1)] void Reference(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float light = LampLight(pixel);
  uint visible = 0;
  if (light > 0)
    for (uint s = 0; s < box_min_x; ++s) visible += LocalVisibility(pixel, false, local_frame + s) == kVisible ? 1 : 0;
  const uint at = id.y * out_pitch + id.x;
  Out.Store(at * 4, visible);
  Out.Store((rect_size.y * out_pitch + at) * 4, asuint(light));
}

#endif
