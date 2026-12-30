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
//                                    2 facing away, 3 sky, 4 outside light volume, 100 + the percentage that sees the
//                                    light where its rays disagree). DETAIL=1: the test's diagnosis,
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
//                                    Discards when Fit != 0 so the game's shadow map stays, and so it does in the
//                                    frames a pixel in faint light sends no ray (GoesOut).
//   LocalCompositePS (COMPOSITE=1):  Tier 2 game form (unshadowed local lights): reads the game's own light draw
//                                    captured in LocalRows (t8, packed half4 rows over [box_min, box_min + box_size)),
//                                    discards immediately where rgba == 0 (zero rays on unlit/culled/other-deck
//                                    pixels), traces one soft shadow ray where lit, in faint light not in every
//                                    frame (GoesOut), and additively blends onto SceneColor (preserving unshadowed
//                                    rgba when Fit != 0).
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5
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
ByteAddressBuffer LampsIn : register(t14);    // ReSTIR DI: lamps::Lamp records (64 bytes each), then their grid
ByteAddressBuffer LampRemap : register(t15);  // ReSTIR DI: a lamp's index the frame before -> this frame's (~0 gone)
#endif
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
#if COMPOSITE
ByteAddressBuffer LocalRows : register(t8);   // sub-rect copy of scratch R16G16B16A16_FLOAT RT (8 bytes/pixel)
#endif
#if PIXEL || COMPOSITE
Texture2D<float4> GBufferC : register(t7);    // hair's colour (local_flags' bit 13: it is there, and D)
Texture2D<float4> GBufferD : register(t10);   // hair's: the way out of the head (local_flags' bit 5: it is there)
RWByteAddressBuffer Fit : register(u3);       // scene_fit.hlsl's verdict: word 0 == 0 when our scene fits the view
#else
RWByteAddressBuffer Out : register(u0);
#if DETAIL
RWByteAddressBuffer Detail : register(u1);  // the test's diagnosis: 128 bytes a pixel (Visibility above)
#endif
#if MARKS
RWByteAddressBuffer Fit : register(u3);     // a test's form with the view's marks (tests/ray_lift.hpp)
#endif
#if DIRECT
RWByteAddressBuffer Reservoirs : register(u1);  // ReSTIR DI: DiInitial's reservoirs (after the temporal step)
RWByteAddressBuffer History : register(u2);     // ReSTIR DI: DiShade's (after the spatial step), the next frame's
RWByteAddressBuffer FrameLight : register(u3);  // this frame's light a pixel, luminance (the test's noise measures)
#endif
#endif

cbuffer View : register(b1) {
#if PIXEL
  float4 ViewRows[FF7RT_VIEW_ROWS_EXPOSED];
#else
  float4 ViewRows[FF7RT_VIEW_ROWS];
#endif
};
cbuffer Light : register(b2) {                // the game's DeferredLightUniforms (112 bytes)
  float4 LightRows[7];
};
cbuffer Constants : register(b0, space99) {
  float normal_bias;       // [0] cm
  float normal_scale;      // [1] per cm of distance from camera
  float light_bias;        // [2] cm
  uint hair;               // [3] hair_light.hpp's HairWord
  uint out_pitch;          // [4] compute: pixels/row in Out; COMPOSITE: row pitch in bytes of LocalRows
  uint alpha_records;      // [5] alpha.hlsli limits
  uint alpha_uv_slots;     // [6]
  uint alpha_mask_slots;   // [7]
  uint local_flags;        // [8] bit 0: RR soft area-light disc/capsule sampling; bit 1: rays stopped `clearance`
                           //     short of the source sphere, as the GI's lamps (lamps.hlsli; offline reference only);
                           //     bit 2: two rays opposite each other; bit 5: G-buffer D is bound (the pixel
                           //     forms); bits 8-12: a body's rays (surface_rays.hlsli, PassRaysOf)
  uint local_frame;        // [9] View_StateFrameIndex for white noise
  float clearance;         // [10] cm stopped short of the light's source point (avoids fixture self-shadowing)
  uint box_min_x;          // [11] COMPOSITE: sub-rect left (pixels); Reference: the rays a pixel
  uint box_min_y;          // [12] COMPOSITE: sub-rect top (pixels)
  uint box_size_x;         // [13] COMPOSITE: sub-rect width (pixels)
  uint box_size_y;         // [14] COMPOSITE: sub-rect height (pixels)
#if PIXEL || COMPOSITE
  float sure_light;        // [15] GoesOut: the light (pre-exposed) that is worth its rays in every frame; 0: all is
#else
  uint lamp_count;         // [15] DIRECT's ReSTIR DI: the lamps in LampsIn
#endif
  uint di_flags;           // [16] kDiTemporal, kDiNoPermute, kDiRemap, kDiVisibilityReuse; bits 8-11 the spatial
                           //      neighbours (form C)
  uint di_candidates;      // [17] form A's candidates at most
  float di_m_cap;          // [18] the history's M at most
  float di_radius;         // [19] the spatial neighbours' reach (pixels)
};

#include "lighting/alpha.hlsli"
#include "lighting/light_origin.hlsli"
#include "lighting/scene_rays.hlsli"
#if PIXEL || COMPOSITE || MARKS
#define FF7RT_PIXEL_MARKS Fit
#endif
#include "lighting/surface_rays.hlsli"  // Hash, Random, kHair
#include "lighting/hair_light.hlsli"

static const uint kVisible = 255, kShadowed = 0, kFacingAway = 2, kSky = 3, kOutside = 4;
// The offline tests' code for a share of a pixel's rays (sun_shadow.hlsl's).
uint ShareCode(float share) { return share >= 1 ? kVisible : share <= 0 ? kShadowed : 100u + uint(round(share * 100)); }
static const uint kCasters = 0x01;  // InstanceMask bits (draws.hpp)
#if DETAIL
static uint4 g_detail[8];  // LocalVisibility's diagnosis for Visibility (one pixel a thread)
#endif
static const uint kTwoSidedFoliage = 6;  // and surface_rays.hlsli's kHair

uint ShadingModel(uint2 pixel) {
  return uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
}

// A lamp's own number for the noise of its rays: its place to a centimetre, so that lamps that light one pixel differ.
uint LampSeed(float4 rows[7]) {
  return Hash(asuint(int(round(rows[1].x))) * 0x9E3779B1u ^
              Hash(asuint(int(round(rows[1].y))) * 0x85EBCA77u ^ asuint(int(round(rows[1].z)))));
}

// Picks a point on the light's area source (disc of SourceRadius + segment of SourceLength along Tangent) for ray `i` of
// `rays`, when the RR soft-shadow flag is set: independent per-pixel, per-frame, per-light white noise, its second ray
// opposite the first; or a net over the pixels (skin). `rows` the light's DeferredLightUniforms.
float3 SampleLightTarget(float4 rows[7], uint2 pixel, uint frame, float3 light_pos, float3 l_dir, float d, float source_radius,
                         float source_length, float stop, PassRays rays, uint i) {
  if ((local_flags & 1u) == 0 || (!(source_radius > 0) && !(source_length > 0))) return light_pos;
  const uint lseed = LampSeed(rows);
  uint h = Hash(pixel.x * 0x8DA6B343u ^
                     Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ lseed ^ 0x3C6Eu)));
  float3 target = light_pos;
  if (source_length > 0) {
    const float3 tan_raw = rows[4].xyz;
    const float tan_len2 = dot(tan_raw, tan_raw);
    if (tan_len2 > 1e-6) {
      const uint q = rays.net ? NetPoint(pixel, frame, lseed ^ 0x9D2C5680u, i, rays.log2_n).x : h;
      const float w = float(q >> 8) * (1.0 / 16777216.0) - 0.5;
      target += (tan_raw * rsqrt(tan_len2)) * (w * source_length);
      h = Hash(h);
    }
  }
  if (source_radius > 0) {
    const float2 u = UnitPoint(rays.net ? NetPoint(pixel, frame, lseed, i, rays.log2_n) : uint2(h, Hash(h)));
    // Clamp effective disc radius so samples stay well clear of the shaded surface.
    const float eff_r = min(source_radius, max(0.0, d - stop) * 0.5);
    if (eff_r > 0) {
      const float3 t = normalize(abs(l_dir.z) < 0.999 ? cross(l_dir, float3(0, 0, 1)) : cross(l_dir, float3(1, 0, 0)));
      const float3 b = cross(l_dir, t);
      const float r = sqrt(u.x) * eff_r, a = 6.2831853 * u.y;
      target += r * (cos(a) * t + sin(a) * b);
    }
  }
  // Mirror both the disc and the spot along a tube's length.
  return !rays.net && i != 0 ? light_pos + (light_pos - target) : target;
}

// The light's visibility at the pixel by one shadow ray, `i` of `rays` (kVisible, kShadowed; kFacingAway, kSky, kOutside
// with none), `rows` its DeferredLightUniforms: b2's (LocalVisibility) or a lamp of the ring's (ReSTIR DI, DIRECT).
// `share`: what a visible light brings of its light, 1 or what the hair in the way lets past (hair_light.hlsli).
uint LocalVisibilityOf(float4 rows[7], uint2 pixel, bool force_facing, uint frame, PassRays rays, uint i,
                       out float share) {
  share = 1;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return kSky;
  const float inv_radius = rows[1].w;
  if (!(inv_radius > 0)) return kOutside;
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 light_pos = TranslateLight(rows[1].xyz, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz);
  const float3 to_light = light_pos - surface;
  const float d2 = dot(to_light, to_light);
  if (!(d2 * inv_radius * inv_radius < 1.0) || !(d2 > 1e-4)) return kOutside;
  const float d = sqrt(d2);
  const float3 l_dir = to_light / d;
  const float source_radius = max(0.0, rows[6].x);
  const float source_length = max(0.0, rows[6].y);
  if (d <= source_radius) return kVisible;
  const float spot_cos = rows[5].x;
  if (spot_cos > -2.0) {
    const float3 axis_raw = rows[3].xyz;
    const float axis_len2 = dot(axis_raw, axis_raw);
    if (axis_len2 > 1e-6) {
      const float3 axis = axis_raw * rsqrt(axis_len2);
      if (dot(l_dir, axis) <= spot_cos) return kOutside;
    }
  }
  const float cam_dist = length(surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  const uint model = ShadingModel(pixel);
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  float3 origin;
  if (model == kHair) {
#if PIXEL || COMPOSITE
    if ((local_flags & 32u) != 0 && BehindHead(GBufferD.Load(int3(pixel, 0)).rgb, l_dir)) return kFacingAway;
#endif
    origin = HairRayOrigin(surface, l_dir, normal_scale * cam_dist, hair);
  } else {
    const float facing = dot(normal, l_dir);
    const float sin_a = saturate(source_radius / max(d, 1.0));
    if (!force_facing && facing <= -sin_a && !LitFromBehind(model)) return kFacingAway;
    const float side = model == kTwoSidedFoliage && facing < 0 ? -1 : 1;
    origin = LampShadowOrigin(OverOurs(int2(pixel), surface, normal), normal, side, l_dir, cam_dist, normal_bias,
                              normal_scale, light_bias);
  }
  // Stop at least 1.2 * SourceRadius short of the target point (the front of the emissive sphere/housing) so disc
  // samples on lights mounted flush against a ceiling or inside a fixture do not self-shadow open lit floors.
#if DIRECT
  // Below 0 a lamp the game shadows: by the same number, or by the bit it asks for its shadow with in its own rows.
  const float extra = (asuint(rows[0].z) & 0x20000u) != 0 ? -1.0 : rows[0].x;
#else
  const float extra = 0;  // (the pass's `clearance` is by the kind of lamp it is drawn for: addon_passes_lights.cpp)
#endif
  const float stop =
      LampStop(source_radius, extra, (local_flags & 2u) != 0 ? source_radius + max(0.0, clearance) : clearance);
  const float3 target = SampleLightTarget(rows, pixel, frame, light_pos, l_dir, d, source_radius, source_length, stop,
                                          rays, i);
  const float3 to_target = target - origin;
  const float target_d = length(to_target);
  const float tmax = target_d - stop;
  if (!(tmax > 0)) return kVisible;
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = to_target / target_d;
  ray.TMin = 0;
  ray.TMax = tmax;
  if (rays.body) {
    share = LightThroughHair(ray, kCasters, HairLets(hair));
    return share > 0 ? kVisible : kShadowed;
  }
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
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT || ThroughCrack(ray, kCasters) ? kShadowed : kVisible;
}

uint LocalVisibility(uint2 pixel, bool force_facing, uint frame, PassRays rays, uint i, out float share) {
  float4 rows[7];
  [unroll] for (uint k = 0; k < 7; ++k) rows[k] = LightRows[k];
  return LocalVisibilityOf(rows, pixel, force_facing, frame, rays, i, share);
}

uint LocalVisibility(uint2 pixel, bool force_facing, uint frame, PassRays rays, uint i) {
  float share;
  return LocalVisibility(pixel, force_facing, frame, rays, i, share);
}

// One ray of white noise.
PassRays OneRay(bool body) {
  PassRays r;
  r.log2_n = 0;
  r.net = false;
  r.body = body;
  return r;
}

// The share of the pixel's rays that reach the light: 1 for the sky and outside its volume, 0 facing away. `code` for the
// offline test.
float LocalLight(uint2 pixel, bool force_facing, out uint code) {
  // A point source, or the form without the disc: one ray at its centre.
  const bool area = (local_flags & 1u) != 0 && (any(LightRows[6].xy > 0) || (local_flags & 8u) != 0);
  PassRays rays = PassRaysOf(int2(pixel), ShadingModel(pixel), (local_flags >> 2) & 1u, local_flags);
  if (!area) rays = OneRay(rays.body);
  float open = 0;
  code = kVisible;
  [loop] for (uint i = 0; i < 1u << rays.log2_n && (code == kVisible || code == kShadowed); ++i) {
    float lets;
    code = LocalVisibility(pixel, force_facing, local_frame, rays, i, lets);
    open += code == kVisible ? lets : 0;
  }
  if (code != kVisible && code != kShadowed) return code == kFacingAway ? 0.0 : 1.0;  // (no ray needed)
  const float share = open / float(1u << rays.log2_n);
  code = ShareCode(share);
  return share;
}

// The light's unshadowed light at the pixel's surface, luminance, as lamps.hlsli's LampsOverPi lights a hit (x pi): its
// window, spot and the source sphere's horizon; 0 outside its reach or facing away. `through`: a surface that is lit from
// behind too counts as facing it.
float LampLight(uint2 pixel, bool through) {
  const float device_z = Depth.Load(int3(pixel, 0));
  const float inv_radius = LightRows[1].w;
  if (!(device_z > 0) || !(inv_radius > 0)) return 0;
  const float3 to = TranslateLight(LightRows[1].xyz, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz) - SurfaceAt(int2(pixel), device_z);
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
  const uint model = ShadingModel(pixel);
  float nol = model == kHair || (through && LitFromBehind(model))
                  ? 1
                  : dot(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), l);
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

#if PIXEL || COMPOSITE
// A lamp's light fades long before its reach ends, and in daylight most of what it reaches takes next to nothing from it:
// a ray a pixel and frame for that is not worth its time (docs/recon.md, "Rays for faint lamps"). Where the lamp brings
// a pixel `sure_light` its rays go out in every frame, where it brings less as often as that is a part of it, by a lot
// of the pixel's own in every frame. What they find then stands for the frames without them, so the light is the same in
// the mean, and its noise at most half of `sure_light`: Ray Reconstruction gathers it as it does the bounced light's.
// What the game blurs before that, and strands, keep their rays (surface_rays.hlsli, PassRaysOf).
static const float kLeastOdds = 0.125;

float OddsOf(uint2 pixel, float light) {
  if (!(sure_light > 0) || BodyPixel(int2(pixel), ShadingModel(pixel))) return 1;
  return clamp(light / sure_light, kLeastOdds, 1);
}

bool GoesOut(uint2 pixel, float odds) {
  uint state = Hash(pixel.x * 0x8DA6B343u ^
                    Hash(pixel.y * 0xD8163841u ^ Hash(local_frame * 0xCB1AB31Fu ^ LampSeed(LightRows) ^ 0x51EDu)));
  return Random(state) < odds;
}
#endif

#if PIXEL || COMPOSITE
float3 GameThinFilm(float2 uv) { return 0; }  // (hair has none)
#include "direct/direct_light.hlsli"
#include "lighting/hair_gleam.hlsli"

float LampOnHair(uint2 pixel) {
  if ((local_flags & kHairSeen) == 0 || ShadingModel(pixel) != kHair) return 1;
  const float3 surface = SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0)));
  const float3 to = TranslateLight(LightRows[1].xyz, ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz) - surface;
  return HairKeeps(pixel, normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface), normalize(to));
}
#endif

#if PIXEL

float4 LocalShadowPS(float4 position : SV_Position) : SV_Target {
  if (Fit.Load(0) != 0) discard;
  // By what a white surface there would give back of the lamp's light. (No other discard before a ray: LocalCompositePS.)
  const uint2 pixel = uint2(position.xy);
  const float light = sure_light > 0 ? LampLight(pixel, true) * (ViewRows[FF7RT_ROW_PRE_EXPOSURE].y / 3.14159265) : 0;
  const bool goes = GoesOut(pixel, OddsOf(pixel, light));
  float vis = 0;
  if (goes) {
    uint code;
    vis = LocalLight(pixel, false, code);
    if (vis > 0) vis *= LampOnHair(pixel);
  }
  if (!goes) discard;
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
  float share = 0;
  if (pixel.x >= box_min_x && pixel.y >= box_min_y) {
    const uint2 rel = pixel - uint2(box_min_x, box_min_y);
    if (rel.x < box_size_x && rel.y < box_size_y) {
      const uint2 raw = LocalRows.Load2(rel.y * out_pitch + rel.x * 8);
      rgba = float4(f16tof32(raw.x & 0xFFFFu), f16tof32(raw.x >> 16), f16tof32(raw.y & 0xFFFFu),
                    f16tof32(raw.y >> 16));
      if (rgba.r > 0 || rgba.g > 0 || rgba.b > 0 || rgba.a > 0) {
        const float odds = OddsOf(pixel, dot(max(rgba.rgb, 0), float3(0.2126, 0.7152, 0.0722)));
        const bool fits = Fit.Load(0) == 0;
        share = fits ? 0 : 1;
        if (fits && GoesOut(pixel, odds)) {
          uint code;
          share = LocalLight(pixel, true, code) / odds;
          if (share > 0) share *= LampOnHair(pixel);
        }
      }
    }
  }
  if (!(share > 0)) discard;
  return rgba * share;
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
  uint code;
  LocalLight(pixel, false, code);
  Out.Store((id.y * out_pitch + id.x) * 4, code);
#if DETAIL
  for (uint k = 0; k < 8; ++k) Detail.Store4((id.y * out_pitch + id.x) * 128 + k * 16, g_detail[k]);
#endif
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

#include "direct/direct_light.hlsli"
#include "lamps/lamp_grid.hlsli"
#include "lamps/lamp_light.hlsli"

// The surface DirectLight and ReSTIR DI light at a pixel (its point in translated world); false on the sky.
bool DirectSurfaceAt(uint2 pixel, out GameSurface s, out float3 surface) {
  s = (GameSurface)0;
  surface = 0;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return false;
  surface = SurfaceAt(int2(pixel), device_z);
  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  const int3 at3 = int3(pixel, 0);
  s = MakeGameSurface(GBufferA.Load(at3), GBufferB.Load(at3), GBufferC.Load(at3), GBufferD.Load(at3),
                      GBufferE.Load(at3), v, ScreenSpaceAO.Load(at3), 0.0, 1.0);
  return true;
}

// Accumulates one lamp's light into Out's four planes of float4 a pixel (out_pitch x the view's height each): the
// diffuse (with the part lit from every direction) and the specular, unshadowed (when box_min_y & 1); the light
// through `box_min_x` of our rays to its source, the visible share times box_size_x's float (a dispatch's weight; and
// its luminance into FrameLight when box_min_y & 16); and the light with the game's attenuation as its shadow (when
// box_min_y & 4). box_min_y & 2: the lamp's light texture; box_min_y & 8: the light is the sun (GameSunRadiance),
// unshadowed, into planes 0 and 1. Bit 32 uses the stamped angular image.
// Bit 64 evaluates the shadowed reference with PT's material AO alone.
[numthreads(8, 8, 1)] void DirectLight(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  GameSurface s;
  float3 surface;
  if (!DirectSurfaceAt(pixel, s, surface)) return;
  const int3 at3 = int3(pixel, 0);
  float4 rows[7];
  [unroll] for (uint k = 0; k < 7; ++k) rows[k] = LightRows[k];
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 diffuse, specular, l;
  g_as_game = true;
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
  // The all-lamps reference rebuilds a lamp from its compact record.
  // The independent source texture comparison above reads the original SRV.
  if (box_min_y & 32u) tint = AngularEmission(asuint(rows[0].w), l);
  diffuse *= tint;
  specular *= tint;
  float3 light = diffuse + specular;
  if ((box_min_y & 64u) != 0) {
    // The comparison with the raster draw still needs the game AO
    // contribution for the first two planes. The player integrator traces visibility itself.
    GameAoTerms(1.0, s.model == kGameEye ? 1.0 : s.gc.a, s.aoc, s.sqrt_one_minus_ao);
    s.eye_sqrt_one_minus_ao = 0;
    float3 d, spec;
    g_as_game = false;
    GameLampRadiance(s, surface, pre, rows, 1.0, d, spec, l);
    g_as_game = true;
    light = (d + spec) * tint;
  }
  if (!any(light > 0) && !any(diffuse + specular > 0)) return;
  const uint plane = out_pitch * rect_size.y, at = id.y * out_pitch + id.x;
  const uint4 offsets = uint4(at, plane + at, 2 * plane + at, 3 * plane + at) * 16;
  if (box_min_y & 1u) {
    Out.Store3(offsets.x, asuint(asfloat(Out.Load3(offsets.x)) + diffuse));
    Out.Store3(offsets.y, asuint(asfloat(Out.Load3(offsets.y)) + specular));
  }
  if (box_min_x > 0) {
    uint visible = 0;
    for (uint r = 0; r < box_min_x; ++r)
      visible += LocalVisibility(pixel, false, local_frame + r, OneRay(IsBody(s.model)), 0) == kVisible ? 1 : 0;
    const float weight = asfloat(box_size_x) * float(visible) / float(box_min_x);
    Out.Store3(offsets.z, asuint(asfloat(Out.Load3(offsets.z)) + light * weight));
    if (box_min_y & 16u)
      FrameLight.Store(at * 4, asuint(asfloat(FrameLight.Load(at * 4)) + dot(light, kDirectLum) * weight));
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

// --- Build 67: ReSTIR DI (the lamps' direct light at a fixed cost, one shadow ray a pixel a frame) ---
static const uint kDiTemporal = 1u;
static const uint kDiNoPermute = 2u;
static const uint kDiRemap = 4u;
static const uint kDiVisibilityReuse = 8u;

struct DiReservoir {
  uint lamp;
  float W, M, w_sum;
};

DiReservoir EmptyDiReservoir() {
  DiReservoir r = (DiReservoir)0;
  r.lamp = ~0u;
  return r;
}

DiReservoir LoadDiReservoir(RWByteAddressBuffer buf, uint at) {
  const uint4 raw = buf.Load4(at * 16);
  DiReservoir r;
  r.lamp = raw.x;
  r.W = asfloat(raw.y);
  r.M = asfloat(raw.z);
  r.w_sum = 0;
  if (!isfinite(r.W) || !isfinite(r.M) || !(r.M > 0)) {
    r.lamp = ~0u;
    r.W = 0;
    r.M = 0;
  }
  return r;
}

void StoreDiReservoir(RWByteAddressBuffer buf, uint at, DiReservoir r) {
  buf.Store4(at * 16, uint4(r.lamp, asuint(r.W), asuint(r.M), 0));
}

// Rebuilds DeferredLightUniforms' 7 rows from a lamps::Lamp record (64 bytes in LampsIn).
void LampToRows(uint i, out float4 rows[7]) {
  const uint at = i * 64;
  const float4 a = asfloat(LampsIn.Load4(at));
  const float4 b = asfloat(LampsIn.Load4(at + 16));
  const float4 c = asfloat(LampsIn.Load4(at + 32));
  const float4 d = asfloat(LampsIn.Load4(at + 48));
  rows[0] = float4(d.w, 0, 0, 0);  // (lamps::Lamp's `extra`)
  rows[1] = float4(a.xyz, LampOwnReach(c, d.x, a.w));
  rows[2] = float4(b.xyz, 0);
  rows[3] = float4(c.xyz, 0);
  rows[4] = 0;
  rows[5] = float4(c.w, d.x, 0, 0);
  rows[6] = float4(b.w, 0, 0, 0);
}

float3 DiRadiance(GameSurface s, float3 surface, float3 pre, uint lamp_idx, out float4 rows[7]) {
  LampToRows(lamp_idx, rows);
  float3 diffuse, specular, l;
  GameLampRadiance(s, surface, pre, rows, 1.0, diffuse, specular, l);
  return (diffuse + specular) * AngularEmission(LampsIn.Load(lamp_idx * 64 + 56), l);
}

float DiTarget(GameSurface s, float3 surface, float3 pre, uint lamp_idx) {
  float4 rows[7];
  return dot(DiRadiance(s, surface, pre, lamp_idx, rows), kDirectLum);
}

bool DiSameSurface(GameSurface a, float3 pos_a, float dist_a, GameSurface b, float3 pos_b, float dist_b) {
  if (a.model == kGameHair || b.model == kGameHair)
    return a.model == b.model && abs(dist_b - dist_a) < 0.05 * max(dist_a, 1.0);
  return dot(a.n, b.n) > 0.9 && abs(dot(pos_b - pos_a, a.n)) < 0.01 * max(dist_a, 1.0);
}

// Form A (RIS over the pixel's cell's live lamps) and, when kDiTemporal is set, form B (temporal reuse with
// permuted pixel, lamp index remap, M cap and generalized balance heuristic). Writes Reservoirs (u1).
[numthreads(8, 8, 1)] void DiInitial(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint at = id.y * out_pitch + id.x;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  GameSurface s;
  float3 surface;
  if (!DirectSurfaceAt(pixel, s, surface)) {
    StoreDiReservoir(Reservoirs, at, EmptyDiReservoir());
    return;
  }
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(local_frame * 0xCB1AB31Fu ^ 0x4D11u)));

  // Form A: RIS from the pixel's cell's live lamps (every one if <= di_candidates, else di_candidates drawn uniformly).
  DiReservoir mine = EmptyDiReservoir();
  mine.M = 1.0;
  float mine_target = 0.0;
  LampLists cell;
  if (LampCell(surface - pre, cell) && cell.own > 0) {
    const uint count = cell.own;
    const uint n_cand = max(di_candidates, 1u);
    const bool all_in_cell = count <= n_cand;
    const uint iters = all_in_cell ? count : n_cand;
    const float inv_pdf = all_in_cell ? 1.0 : float(count) / float(n_cand);
    [loop] for (uint k = 0; k < iters; ++k) {
      const uint idx = all_in_cell ? k : min(uint(Random(state) * float(count)), count - 1u);
      const uint lamp_i = LampOfCell(cell, idx);
      const float target = DiTarget(s, surface, pre, lamp_i);
      const float w = target * inv_pdf;
      mine.w_sum += w;
      if (w > 0 && Random(state) * mine.w_sum < w) {
        mine.lamp = lamp_i;
        mine_target = target;
      }
    }
    mine.W = mine.lamp != ~0u && mine_target > 0 ? mine.w_sum / mine_target : 0.0;
  }

  // Form B: temporal reuse from History (u2), permuted by 0 or 1 a side each frame on the same surface.
  if ((di_flags & kDiTemporal) != 0 && di_m_cap > 0) {
    int2 q = int2(id.xy);
    GameSurface s_q = s;
    float3 surface_q = surface;
    bool moved = false;
    if ((di_flags & kDiNoPermute) == 0) {
      const uint p = Hash(local_frame * 0x2C1B3C6Du ^ 0x51u) & 3u;
      const int2 permuted = int2(id.xy) ^ int2(p & 1u, p >> 1);
      if (any(permuted != int2(id.xy)) && all(permuted >= 0) && all(permuted < int2(rect_size))) {
        const uint2 q_pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(permuted);
        GameSurface sq;
        float3 surf_q;
        if (DirectSurfaceAt(q_pixel, sq, surf_q)) {
          const float dist_p = length(surface - eye);
          const float dist_q = length(surf_q - eye);
          if (DiSameSurface(s, surface, dist_p, sq, surf_q, dist_q)) {
            q = permuted;
            s_q = sq;
            surface_q = surf_q;
            moved = true;
          }
        }
      }
    }
    DiReservoir last = LoadDiReservoir(History, uint(q.y) * out_pitch + uint(q.x));
    if (last.M > 0) {
      if (last.lamp != ~0u && (di_flags & kDiRemap) != 0)
        last.lamp = last.lamp < lamp_count ? LampRemap.Load(last.lamp * 4) : ~0u;
      if (last.lamp >= lamp_count) {
        last.lamp = ~0u;
        last.W = 0;
      }
      last.M = min(last.M, di_m_cap);
      DiReservoir comb = EmptyDiReservoir();
      const float w_mine = mine_target * mine.W * mine.M;
      comb.w_sum = w_mine;
      comb.M = mine.M;
      if (w_mine > 0) comb.lamp = mine.lamp;
      bool took_last = false;
      const float t_last = last.lamp != ~0u ? DiTarget(s, surface, pre, last.lamp) : 0.0;
      const float w_last = t_last * last.W * last.M;
      comb.w_sum += w_last;
      comb.M += last.M;
      if (w_last > 0 && Random(state) * comb.w_sum < w_last) {
        comb.lamp = last.lamp;
        took_last = true;
      }
      if (comb.lamp != ~0u) {
        const float target = took_last ? t_last : mine_target;
        if (moved) {
          const float ps = DiTarget(s_q, surface_q, pre, comb.lamp);
          const float pi = took_last ? ps : target;
          const float pi_sum = target * mine.M + ps * last.M;
          const float w = target > 0 && pi_sum > 0 ? (comb.w_sum / target) * (pi / pi_sum) : 0.0;
          comb.W = isfinite(w) ? w : 0.0;
        } else {
          const float w = target > 0 && comb.M > 0 ? (comb.w_sum / target) / comb.M : 0.0;
          comb.W = isfinite(w) ? w : 0.0;
        }
      }
      mine = comb;
    }
  }
  StoreDiReservoir(Reservoirs, at, mine);
}

// Form C (optional spatial reuse over 1-2 neighbours) + final shading through one soft shadow ray, accumulating into
// Out (u0) and writing this frame's luminance to FrameLight (u3). Writes next frame's History (u2).
[numthreads(8, 8, 1)] void DiShade(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint at = id.y * out_pitch + id.x;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  GameSurface s;
  float3 surface;
  if (!DirectSurfaceAt(pixel, s, surface)) {
    StoreDiReservoir(History, at, EmptyDiReservoir());
    FrameLight.Store(at * 4, 0u);
    return;
  }
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 eye = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float dist_p = length(surface - eye);
  DiReservoir mine = LoadDiReservoir(Reservoirs, at);
  DiReservoir r = mine;
  const uint spatial = (di_flags >> 8) & 15u;
  if (spatial > 0) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(local_frame * 0xCB1AB31Fu ^ 0x7A2Du)));
    r = EmptyDiReservoir();
    const float t_mine = mine.lamp != ~0u ? DiTarget(s, surface, pre, mine.lamp) : 0.0;
    const float w_mine = t_mine * mine.W * mine.M;
    r.w_sum = w_mine;
    r.M = mine.M;
    if (w_mine > 0) r.lamp = mine.lamp;

    static const uint kMaxTaken = 5;
    uint2 taken_pixel[kMaxTaken];
    float taken_m[kMaxTaken];
    taken_pixel[0] = pixel;
    taken_m[0] = mine.M;
    uint taken = 1;
    uint selected = 0;

    const uint n_spatial = min(spatial, kMaxTaken - 1u);
    [loop] for (uint k = 0; k < n_spatial; ++k) {
      const float rad = di_radius * sqrt(Random(state));
      const float ang = 6.2831853 * Random(state);
      const int2 q = int2(id.xy) + int2(round(rad * float2(cos(ang), sin(ang))));
      if (any(q < 0) || any(q >= int2(rect_size)) || all(q == int2(id.xy))) continue;
      const uint2 q_pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + uint2(q);
      GameSurface sq;
      float3 surf_q;
      if (!DirectSurfaceAt(q_pixel, sq, surf_q)) continue;
      if (!DiSameSurface(s, surface, dist_p, sq, surf_q, length(surf_q - eye))) continue;
      const DiReservoir nb = LoadDiReservoir(Reservoirs, uint(q.y) * out_pitch + uint(q.x));
      if (!(nb.M > 0)) continue;
      const float t_nb = nb.lamp != ~0u ? DiTarget(s, surface, pre, nb.lamp) : 0.0;
      const float w_nb = t_nb * nb.W * nb.M;
      r.w_sum += w_nb;
      r.M += nb.M;
      if (w_nb > 0 && Random(state) * r.w_sum < w_nb) {
        r.lamp = nb.lamp;
        selected = taken;
      }
      taken_pixel[taken] = q_pixel;
      taken_m[taken] = nb.M;
      ++taken;
    }

    if (r.lamp != ~0u) {
      const float target = DiTarget(s, surface, pre, r.lamp);
      float pi = target;
      float pi_sum = target * taken_m[0];
      [loop] for (uint k = 1; k < taken; ++k) {
        GameSurface sk;
        float3 surf_k;
        DirectSurfaceAt(taken_pixel[k], sk, surf_k);
        const float pk = DiTarget(sk, surf_k, pre, r.lamp);
        pi_sum += pk * taken_m[k];
        if (k == selected) pi = pk;
      }
      const float w = target > 0 && pi_sum > 0 ? (r.w_sum / target) * (pi / pi_sum) : 0.0;
      r.W = isfinite(w) ? w : 0.0;
    } else {
      r.W = 0.0;
    }
  }

  float3 shaded = 0;
  if (r.lamp != ~0u && r.W > 0) {
    float4 rows[7];
    const float3 light = DiRadiance(s, surface, pre, r.lamp, rows);
    if (any(light > 0)) {
      float share;
      if (LocalVisibilityOf(rows, pixel, false, local_frame, OneRay(IsBody(s.model)), 0, share) == kVisible) {
        shaded = light * r.W;
      } else if ((di_flags & kDiVisibilityReuse) != 0) {
        r.lamp = ~0u;
        r.W = 0.0;
      }
    }
  }
  if (any(shaded > 0)) Out.Store3(at * 16, asuint(asfloat(Out.Load3(at * 16)) + shaded));
  FrameLight.Store(at * 4, asuint(dot(shaded, kDirectLum)));
  StoreDiReservoir(History, at, r);
}
#endif

[numthreads(8, 8, 1)] void Reference(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float light = LampLight(pixel, false);
  uint visible = 0;
  if (light > 0)
    for (uint s = 0; s < box_min_x; ++s)
      visible += LocalVisibility(pixel, false, local_frame + s, OneRay(IsBody(ShadingModel(pixel))), 0) == kVisible;
  const uint at = id.y * out_pitch + id.x;
  Out.Store(at * 4, visible);
  Out.Store((rect_size.y * out_pitch + at) * 4, asuint(light));
}

#endif
