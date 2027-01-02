// Stage 2: the sun's visibility per pixel by ray tracing (docs/plan.md, "Stage 2 design"). From the scene depth's
// surface point (the pixel's centre at its device depth, taken back to translated world with View_ClipToTranslatedWorld,
// as the depth check does), one ray toward the sun (the game's DeferredLightUniforms_Direction, toward the light, read
// from its own constant buffer of the sun's draw) against our TLAS:
// visible when nothing is hit, masked surfaces tested as in the check (alpha.hlsli), only what the game casts shadows
// with (the instance mask's casters bit, draws.hpp).
// The ray starts off the surface because our triangles are the finest LOD resident while the game draws distant meshes
// coarser (docs/recon.md, capture session 3), and the depth is quantized. How, by the pixel's shading model (G-buffer B
// alpha's low four bits, Unreal's numbering; docs/recon.md "Our sun shadows against the game's"):
//   - most models (default lit, cloth, ...): along the G-buffer A normal by normal_bias + normal_scale * distance from
//     the camera, and toward the sun by light_bias. Facing away from the sun they get no ray: the game's lighting
//     multiplies them by N.L, clamped at 0, so the sun does not light them (kFacingAway);
//   - hair (7): Unreal lights hair from every side (its whole sun term is "transmission", scaled by .y), so hair gets a
//     ray whatever it faces, from hair_light.hlsli's HairRayOrigin, and each card of hair on its
//     way takes a share of the light instead of all of it (hair_light.hlsli);
//   - skin (3, 5) and eyes (9): start close enough to see the fringe, taking the opacity at each hair hit.
//     Subsurface (2) and eyes take rays even when facing away (light_origin.hlsli);
//   - two-sided foliage (6): lit through the leaf from behind, so a leaf facing away starts on its sun side (the normal
//     offset reversed) and does not shadow itself.
// The game writes the same visibility into the light attenuation texture's .x and .y (Kalm: identical on every pixel
// of every shading model), so ours is one value for both.
//   Visibility (8, 8): the offline test's form: per pixel of the view rect, a uint into Out: 255 visible, 0 shadowed
//                      (its rays hit), 2 facing away from the sun with no ray, 3 the sky; 100 + the percentage that sees
//                      the sun where its rays disagree (ShareCode).
//   SunVS / SunPS:     the game's form (PIXEL=1): a full-screen triangle over the view rect (the game's viewport and
//                      scissor) writing the visibility into .x and .y of the light attenuation texture (the pipeline's
//                      write mask), 0 where facing away, 1 for the sky; and, when it is the first of our passes in
//                      its view's frame, the sections' albedo at one cell of a grid (section_albedo.hlsli, stage 4:
//                      G-buffer C t7, the albedo records t8, the sections' slots u2, constants [10] and [11]). Where
//                      our scene does not fit the view (scene_fit.hlsl's verdict, u3: the pause menu) it discards, and
//                      the game's own visibility stays.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5
Texture2D<float4> GBufferB : register(t2);    // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
#if PIXEL
// Stage 4 (section_albedo.hlsli): the sections' albedo sampled where they are seen.
Texture2D<float4> GBufferC : register(t7);      // the game's sRGB view: the base colour, linear
Texture2D<float4> GBufferD : register(t10);     // hair's: the way out of the head (sun_flags' bit 5: it is there)
// And an environment mesh's colour learned where it has no tile (learned_albedo.hlsli).
RWByteAddressBuffer AlbedoRecords : register(u5);
#define LEARN_ENVIRONMENT_ALBEDO 1
RWByteAddressBuffer SectionAlbedo : register(u2);
RWByteAddressBuffer Fit : register(u3);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
ByteAddressBuffer SkyLevelIn : register(t9);    // the sky's buffer: the level's shadow map in it (sun_map.hlsli)
#else
RWByteAddressBuffer Out : register(u0);
#if DETAIL
RWByteAddressBuffer Detail : register(u1);  // the test's diagnosis: 32 bytes a pixel, the ray's committed hit
#endif
#if MARKS
RWByteAddressBuffer Fit : register(u3);  // a test's form with the view's marks (tests/ray_lift.hpp)
#endif
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS_SUN];  // the members in view_layout.h
};
cbuffer Light : register(b2) {  // the game's DeferredLightUniforms of the sun's draw
  float4 LightRows[7];  // Direction (toward the light) in row 3
};
cbuffer Constants : register(b0, space99) {
  float normal_bias;    // cm
  float normal_scale;   // per cm of distance from the camera
  float light_bias;     // cm
  uint hair;            // hair_light.hpp's HairWord
  uint out_pitch;       // pixels per row in Out (the offline form)
  uint alpha_records;   // alpha.hlsli's limits (build 3 (8))
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint sun_flags;  // bit 0, the RR form: each pixel's rays at random points of the sun's disc a frame; bit 1, the View
                   // has what the game scales its sun by (sun_scale.hlsli); bit 2, two
                   // of them, opposite each other; bit 3, the level's shadow map is there (sun_map.hlsli); bit 4, a
                   // test: it alone, no rays; bit 5, G-buffer D is bound (the pixel form); bits 8-12, a body's
                   // (surface_rays.hlsli, PassRaysOf)
  uint sun_frame;  // the frame (the RR form's white noise a pixel and frame)
#if PIXEL
  uint sample_cell;    // section_albedo.hlsli
  uint section_slots;
  uint leaf_limit;
#endif
};

#include "lighting/alpha.hlsli"
#include "lighting/scene_rays.hlsli"
ByteAddressBuffer LeafVertices : register(t11);
#include "lighting/leaf_keep.hlsli"
#if PIXEL || MARKS
#define FF7RT_PIXEL_MARKS Fit
#endif
#include "lighting/surface_rays.hlsli"
#include "lighting/hair_light.hlsli"
#include "lighting/light_origin.hlsli"
#include "direct/sun_scale.hlsli"
#if PIXEL
#include "geometry/section_albedo.hlsli"
#include "direct/sun_map.hlsli"
float3 GameThinFilm(float2 uv) { return 0; }  // (hair has none)
#include "direct/direct_light.hlsli"
#include "lighting/hair_gleam.hlsli"
#endif

static const uint kVisible = 255, kShadowed = 0, kFacingAway = 2, kSky = 3, kNoSun = 4;

// The offline tests' code for a share of a pixel's rays: kVisible, kShadowed, or 100 + its percentage where the rays
// disagree.
uint ShareCode(float share) { return share >= 1 ? kVisible : share <= 0 ? kShadowed : 100u + uint(round(share * 100)); }

// The RR form's direction toward the sun ("Every effect as NVIDIA intends", docs/plan.md, stage 6): a point of the sun's
// disc, uniform over it, by white noise a pixel and frame (lowbias32, as NVIDIA's Ray Reconstruction guide asks: each
// pixel's samples independent of its neighbours' and of its own last frames'). The disc's angular radius is
// asin(SourceRadius) (Unreal: SourceRadius = sin(SourceAngle / 2); the game's 0.00467, 0.54 degrees). Ray
// Reconstruction resolves the penumbra's noise.
float3 ToSunDisc(uint2 pixel, float3 to_sun, PassRays rays, uint i) {
  const float sin_r = saturate(LightRows[6].x);  // DeferredLightUniforms_SourceRadius
  const uint h = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(sun_frame * 0xCB1AB31Fu ^ 0x5E7Du)));
  const float2 u = UnitPoint(rays.net ? NetPoint(pixel, sun_frame, kNetSun, i, rays.log2_n) : uint2(h, Hash(h)));
  // White noise's second ray opposite the first: still uniform over the disc by itself, and the two straddle a
  // straight shadow edge.
  const bool opposite = !rays.net && i != 0;
  const float tan_r = sin_r / sqrt(max(1 - sin_r * sin_r, 1e-6));
  const float3 t = normalize(abs(to_sun.z) < 0.999 ? cross(to_sun, float3(0, 0, 1)) : cross(to_sun, float3(1, 0, 0)));
  const float3 b = cross(to_sun, t);
  const float r = sqrt(u.x) * tan_r, a = 6.2831853 * u.y;
  return normalize(to_sun + (opposite ? -r : r) * (cos(a) * t + sin(a) * b));
}
static const uint kCasters = 0x01;  // InstanceMask bit of what casts shadows (draws.hpp)

// Unreal's shading models (G-buffer B), those with their own ray here.
static const uint kTwoSidedFoliage = 6;  // and surface_rays.hlsli's kHair

// Where the rays toward the sun start at a pixel of the view rect, and how many and what kind they are: kVisible; or
// kFacingAway, kSky, kNoSun (the game scales its sun to nothing there) or kShadowed, which take none. `level`: how much
// of the sun what our scene may not have seen lets come there.
uint SunRayStart(uint2 pixel, float3 to_sun, out float3 origin, out PassRays rays, out float level, out bool face) {
  face = false;
  origin = 0;
  rays = (PassRays)0;
  level = 1;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return kSky;  // reverse Z
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float distance = length(surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  const float material = GBufferB.Load(int3(pixel, 0)).a;
  if ((sun_flags & 2u) != 0 &&
      SunScale((surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz) / max(distance, 1e-3)) <= 0)
    return kNoSun;
  const uint model = uint(round(material * 255)) & 15u;
  face = FineDiffuse(model);
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
#if PIXEL
  if (model == kHair && (sun_flags & 32u) != 0 && BehindHead(GBufferD.Load(int3(pixel, 0)).rgb, to_sun))
    return kFacingAway;
  if ((sun_flags & 8u) != 0) {
    const bool behind = model == kTwoSidedFoliage && dot(normal, to_sun) < 0;
    level = 1 - LevelShade(surface, model == kHair ? to_sun : behind ? -normal : normal, to_sun);
    if (!(level > 0)) return kShadowed;
  }
#endif
  if (model == kHair) {
    rays = PassRaysOf(int2(pixel), model, (sun_flags >> 2) & 1u, sun_flags);
    origin = HairRayOrigin(surface, to_sun, normal_scale * distance, hair);
  } else {
    const float facing = dot(normal, to_sun);
    if (facing <= 0 && !LitFromBehind(model)) return kFacingAway;
    // A leaf facing away starts on its sun side; everything else on the side its normal points to.
    const float side = model == kTwoSidedFoliage && facing < 0 ? -1 : 1;
    rays = PassRaysOf(int2(pixel), model, (sun_flags >> 2) & 1u, sun_flags);
    const float3 place = OverOurs(int2(pixel), surface, normal);
    origin = rays.body ? LampShadowOrigin(place, normal, side, to_sun, distance, normal_bias, normal_scale, light_bias)
                       : place + normal * (side * (normal_bias + normal_scale * distance)) + to_sun * light_bias;
  }
  return kVisible;
}

// The share of the pixel's rays that reach the sun: 1 for the sky and where the game has no sun, 0 facing away. For the
// offline test, `code`:
// kVisible, kShadowed, kFacingAway or kSky, or ShareCode's where the rays disagree; and, with DETAIL, the first ray's
// hit: its instance index, instance ID, geometry index, primitive index, distance and translated world position.
float SunLight(uint2 pixel, out uint code, out uint4 detail0, out uint4 detail1) {
  detail0 = uint4(0xFFFFFFFFu, 0, 0, 0);
  detail1 = uint4(0, 0, 0, 0);
  const float3 to_sun = normalize(LightRows[3].xyz);
  float3 origin;
  PassRays rays;
  float level;
  bool face;
  code = SunRayStart(pixel, to_sun, origin, rays, level, face);
  // (kNoSun: 1, as the game's own shadow pass has it.)
  if (code != kVisible) return code == kFacingAway || code == kShadowed ? 0.0 : 1.0;
  if ((sun_flags & 16u) != 0) return level;
  // A point source, or the form without the disc: one ray at its centre.
  const bool disc = (sun_flags & 1u) != 0 && LightRows[6].x > 0;
  if (!disc) rays.log2_n = 0;
  float open = 0;
  [loop] for (uint i = 0; i < 1u << rays.log2_n; ++i) {
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = disc ? ToSunDisc(pixel, to_sun, rays, i) : to_sun;
    ray.TMin = 0;
    ray.TMax = 1e7;  // 100 km
    if (rays.body) {
      open += LightThroughHair(ray, kCasters, HairLets(hair), face);
      continue;
    }
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
#if PIXEL
    uint leafUsed;
    float3 leafNormal=normalize(GBufferA.Load(int3(pixel,0)).xyz*2-1);
    LeafTrace(query,ray,kCasters,pixel,Depth.Load(int3(pixel,0)),leafNormal,true,leaf_limit,leafUsed);
#else
    TraceScene(query, ray, kCasters);
#endif
    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
      open += ThroughCrack(ray, kCasters, 1e30, true) ? 0 : 1;
#if DETAIL
    } else if (i == 0) {
      const float t = query.CommittedRayT();
      detail0 = uint4(query.CommittedInstanceIndex(), query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                      query.CommittedPrimitiveIndex());
      detail1 = uint4(asuint(t), asuint(ray.Origin + ray.Direction * t));
#endif
    }
  }
  const float share = level * open / float(1u << rays.log2_n);
  code = ShareCode(share);
  return share;
}

#if PIXEL

// A full-screen triangle (no vertex buffers): the rasterizer clips it to the game's viewport and scissor.
float4 SunVS(uint id : SV_VertexID) : SV_Position {
  const float2 p = float2((id << 1) & 2, id & 2);
  return float4(p * float2(2, -2) + float2(-1, 1), 0, 1);
}

float4 SunPS(float4 position : SV_Position) : SV_Target {
  if (Fit.Load(0) != 0) discard;  // our scene does not fit the view: the game's visibility stays
  SampleSection(uint2(position.xy));
  uint code;
  uint4 detail0, detail1;
  float visibility = SunLight(uint2(position.xy), code, detail0, detail1);
  const int3 at = int3(position.xy, 0);
  if ((sun_flags & kHairSeen) != 0 && visibility > 0 && Depth.Load(at) > 0 &&
      (uint(round(GBufferB.Load(at).a * 255)) & 15u) == kHair)
    visibility *= HairKeeps(at.xy, normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz -
                                             SurfaceAt(at.xy, Depth.Load(at))), normalize(LightRows[3].xyz));
  return float4(visibility, visibility, 1, 1);  // the pipeline writes .x and .y only
}

#else

[numthreads(8, 8, 1)] void Visibility(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint code;
  uint4 detail0, detail1;
  SunLight(pixel, code, detail0, detail1);
  Out.Store((id.y * out_pitch + id.x) * 4, code);
#if DETAIL
  Detail.Store4((id.y * out_pitch + id.x) * 32, detail0);
  Detail.Store4((id.y * out_pitch + id.x) * 32 + 16, detail1);
#endif
}

#endif
