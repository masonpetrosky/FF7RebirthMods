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
//   - hair (7): G-buffer A holds the strand's tangent, not a normal, and Unreal lights hair from every side (its whole
//     sun term is "transmission", scaled by .y), so hair gets a ray whatever it faces, starting hair_bias +
//     normal_scale * distance toward the sun: strands within that distance of each other do not shadow each other
//     (the game's shadow map bias does the same), the rest of the scene does;
//   - preintegrated skin (3), subsurface (2), subsurface profile (5) and eye (9): lit past the terminator too (the
//     skin's wrap term at dot(N, L) * 0.5 + 0.5, scaled by .y), so they get a ray when facing away as well, offset
//     along their normal as above: just past the terminator the offset carries the ray clear of its own surface (the
//     lit band the game's shadow map bias gives), further around it crosses it;
//   - two-sided foliage (6): lit through the leaf from behind, so a leaf facing away starts on its sun side (the normal
//     offset reversed) and does not shadow itself.
// The game writes the same visibility into the light attenuation texture's .x and .y (Kalm: identical on every pixel
// of every shading model), so ours is one value for both.
//   Visibility (8, 8): the offline test's form: per pixel of the view rect, a uint into Out: 255 visible, 0 shadowed
//                      (a ray hit), 2 facing away from the sun with no ray, 3 the sky.
//   SunVS / SunPS:     the game's form (PIXEL=1): a full-screen triangle over the view rect (the game's viewport and
//                      scissor) writing the visibility into .x and .y of the light attenuation texture (the pipeline's
//                      write mask), 0 where facing away, 1 for the sky; and, when it is the first of our passes in
//                      its view's frame, the sections' albedo at one cell of a grid (section_albedo.hlsli, stage 4:
//                      G-buffer C t7, the albedo records t8, the sections' slots u2, constants [10] and [11]). Where
//                      our scene does not fit the view (scene_fit.hlsl's verdict, u3: the pause menu) it discards, and
//                      the game's own visibility stays.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5 (hair: its tangent)
Texture2D<float4> GBufferB : register(t2);    // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
#if PIXEL
// Stage 4 (section_albedo.hlsli): the sections' albedo sampled where they are seen.
Texture2D<float4> GBufferC : register(t7);      // the game's sRGB view: the base colour, linear
// And an environment mesh's colour learned where it has no tile (learned_albedo.hlsli).
RWByteAddressBuffer AlbedoRecords : register(u5);
#define LEARN_ENVIRONMENT_ALBEDO 1
RWByteAddressBuffer SectionAlbedo : register(u2);
RWByteAddressBuffer Fit : register(u3);         // scene_fit.hlsl's verdict: word 0, 0 when our scene fits the view
#else
RWByteAddressBuffer Out : register(u0);
#if DETAIL
RWByteAddressBuffer Detail : register(u1);  // the test's diagnosis: 32 bytes a pixel, the ray's committed hit
#endif
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Light : register(b2) {  // the game's DeferredLightUniforms of the sun's draw
  float4 LightRows[7];  // Direction (toward the light) in row 3
};
cbuffer Constants : register(b0, space99) {
  float normal_bias;    // cm
  float normal_scale;   // per cm of distance from the camera
  float light_bias;     // cm
  float hair_bias;      // cm, toward the sun
  uint out_pitch;       // pixels per row in Out (the offline form)
  uint alpha_records;   // alpha.hlsli's limits (build 3 (8))
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint sun_flags;  // bit 0, the RR form: each pixel's ray at a random point of the sun's disc a frame
  uint sun_frame;  // the frame (the RR form's white noise a pixel and frame)
#if PIXEL
  uint sample_cell;    // section_albedo.hlsli
  uint section_slots;
#endif
};

#include "alpha.hlsli"
#include "scene_rays.hlsli"
#if PIXEL
#include "section_albedo.hlsli"
#endif

static const uint kVisible = 255, kShadowed = 0, kFacingAway = 2, kSky = 3;

// The RR form's direction toward the sun ("Every effect as NVIDIA intends", docs/plan.md, stage 6): a point of the sun's
// disc, uniform over it, by white noise a pixel and frame (lowbias32, as NVIDIA's Ray Reconstruction guide asks: each
// pixel's samples independent of its neighbours' and of its own last frames'). The disc's angular radius is
// asin(SourceRadius) (Unreal: SourceRadius = sin(SourceAngle / 2); the game's 0.00467, 0.54 degrees). Ray
// Reconstruction resolves the penumbra's noise.
uint SunHash(uint x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

float3 ToSunDisc(uint2 pixel, float3 to_sun, uint frame, bool opposite) {
  const float sin_r = saturate(LightRows[6].x);  // DeferredLightUniforms_SourceRadius
  if ((sun_flags & 1u) == 0 || !(sin_r > 0)) return to_sun;
  const uint h = SunHash(pixel.x * 0x8DA6B343u ^ SunHash(pixel.y * 0xD8163841u ^ SunHash(frame * 0xCB1AB31Fu ^ 0x5E7Du)));
  const float u = float(h >> 8) * (1.0 / 16777216.0), v = float(SunHash(h) >> 8) * (1.0 / 16777216.0);
  const float tan_r = sin_r / sqrt(max(1 - sin_r * sin_r, 1e-6));
  const float3 t = normalize(abs(to_sun.z) < 0.999 ? cross(to_sun, float3(0, 0, 1)) : cross(to_sun, float3(1, 0, 0)));
  const float3 b = cross(to_sun, t);
  const float r = sqrt(u) * tan_r, a = 6.2831853 * v;
  return normalize(to_sun + (opposite ? -r : r) * (cos(a) * t + sin(a) * b));
}
static const uint kCasters = 0x01;  // InstanceMask bit of what casts shadows (draws.hpp)

// Unreal's shading models (G-buffer B), those with their own ray here.
static const uint kSubsurface = 2, kPreintegratedSkin = 3, kSubsurfaceProfile = 5, kTwoSidedFoliage = 6, kHair = 7,
                  kEye = 9;

uint ShadingModel(uint2 pixel) {
  return uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
}

// The sun's visibility at a pixel of the view rect: kVisible, kShadowed, kFacingAway or kSky. DETAIL: `detail` gets
// the hit's instance index, instance ID, geometry index, primitive index, distance and translated world position.
uint SunVisibility(uint2 pixel, uint frame, out uint4 detail0, out uint4 detail1, bool opposite = false) {
  detail0 = uint4(0xFFFFFFFFu, 0, 0, 0);
  detail1 = uint4(0, 0, 0, 0);
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return kSky;  // reverse Z
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float distance = length(surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz);
  const uint model = ShadingModel(pixel);
  const float3 to_sun = normalize(LightRows[3].xyz);
  float3 origin;
  if (model == kHair) {
    origin = surface + to_sun * (hair_bias + normal_scale * distance);
  } else {
    const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
    const float facing = dot(normal, to_sun);
    const bool lit_behind = model == kSubsurface || model == kPreintegratedSkin || model == kSubsurfaceProfile ||
                            model == kEye || model == kTwoSidedFoliage;
    if (facing <= 0 && !lit_behind) return kFacingAway;
    // A leaf facing away starts on its sun side; everything else on the side its normal points to.
    const float side = model == kTwoSidedFoliage && facing < 0 ? -1 : 1;
    origin = surface + normal * (side * (normal_bias + normal_scale * distance)) + to_sun * light_bias;
  }
  RayDesc ray;
  ray.Origin = origin;
  ray.Direction = ToSunDisc(pixel, to_sun, frame, opposite);
  ray.TMin = 0;
  ray.TMax = 1e7;  // 100 km
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  TraceScene(query, ray, kCasters);
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return kVisible;
  const float t = query.CommittedRayT();
  detail0 = uint4(query.CommittedInstanceIndex(), query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                  query.CommittedPrimitiveIndex());
  detail1 = uint4(asuint(t), asuint(ray.Origin + ray.Direction * t));
  return kShadowed;
}

// Keep the first ray's details for the diagnostic view. A second sample only adds information
// for a nonzero source with a valid receiver. The tag 128 is a half-visible disc.
uint SunSamples(uint2 pixel, out uint4 detail0, out uint4 detail1) {
  const uint v = SunVisibility(pixel, sun_frame, detail0, detail1);
  if ((sun_flags & 4u) == 0 || !(LightRows[6].x > 0) || (v != kVisible && v != kShadowed)) return v;
  uint4 unused0, unused1;
  // Opposite taps preserve uniform area sampling and straddle a straight shadow edge.
  return v == SunVisibility(pixel, sun_frame, unused0, unused1, true) ? v : 128u;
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
  uint4 detail0, detail1;
  const uint v = SunSamples(uint2(position.xy), detail0, detail1);
  const float visibility = v == 128u ? 0.5 : (v == kVisible || v == kSky ? 1.0 : 0.0);
  return float4(visibility, visibility, 1, 1);  // the pipeline writes .x and .y only
}

#else

[numthreads(8, 8, 1)] void Visibility(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint4 detail0, detail1;
  Out.Store((id.y * out_pitch + id.x) * 4, SunSamples(pixel, detail0, detail1));
#if DETAIL
  Detail.Store4((id.y * out_pitch + id.x) * 32, detail0);
  Detail.Store4((id.y * out_pitch + id.x) * 32 + 16, detail1);
#endif
}

#endif
