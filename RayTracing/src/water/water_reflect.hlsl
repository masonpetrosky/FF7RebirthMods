// Ray-traced water reflections (WaterReflectCS), on the probes' root signature:
// Reads WaterDepth (t0, R32_FLOAT reversed-Z from WaterGbufPS) and WaterGbuf (t1, R16G16B16A16_FLOAT world-space
// reflection vector R and relative depth gap in w from WaterGbufPS), traces 1 coherent ray per water pixel against our TLAS (environment +
// characters/props) lit by sun, lamps, cascades and emissives, and writes radiance and a projected hit into Out.
// Header: pitch, inverse exposure, debug intensity. At byte 16, 16 bytes per pixel:
// half4(radiance, scaled depth or signed status) and WaterProjection's packed address, weight and subpixel position.
// Positive depth selects our hit, negative selects the environment capture, zero leaves the game in control.
// SPDX-License-Identifier: MIT

#define BOUNCE_EMISSIVE_READ 1
#define NO_SCENE_PIXELS 1
#define WATER_MATERIAL 1
#include "indirect/probes_common.hlsli"
#include "water/water_projection.hlsli"
#include "capture/capture_tests.hlsli"

[numthreads(8, 8, 1)] void WaterReflect(uint3 id : SV_DispatchThreadID) {
  if (id.x == 0 && id.y == 0) {
    const float inverse = 1.0 / max(pre_exposure, 1.0e-10);
    Out.Store3(0, uint3(out_pitch, asuint(inverse), 0u));
  }
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  // A view rect can start away from (0,0). Bound the raw UAV write
  // independently of the game's padded dispatch and the current viewport.
  uint2 extent;
  Depth.GetDimensions(extent.x, extent.y);
  if (any(pixel >= extent)) return;
  const uint off = 16u + (pixel.y * out_pitch + pixel.x) * 16u;

  if (!ProbesWork()) {
    Out.Store4(off, 0);
    return;
  }

  const float water_z = Depth.Load(int3(pixel, 0));
  if (!(water_z > 0.0)) {
    Out.Store4(off, 0);
    return;
  }

  const float4 g = GBufferA.Load(int3(pixel, 0));
  const float r_len = length(g.xyz);
  if (!(r_len > 1e-4)) {
    Out.Store4(off, 0);
    return;
  }
  const uint comparison = SquareTest(rays_and_frame, pixel) & 7u;

  const float3 surf = SurfaceAt(pixel, water_z);
  const float3 cam = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 to_cam = cam - surf;
  const float dist = length(to_cam);
  const float3 v = dist > 1e-4 ? to_cam / dist : float3(0, 0, 1);
  const float3 R = g.xyz / r_len;
  g_water_legacy = ((rays_and_frame & 7u) == 1u || (rays_and_frame & 7u) == 2u);
  g_water_material = comparison != 4u && comparison != 5u;
  const float bias = max(2.0, normal_bias + normal_scale * dist);
  const float3 origin = surf + v * bias;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x5741u)));
  float first_t = -1.0;
  float3 first_normal = -R;
  const float3 sky = BounceSky();
  const float emissive_cap = (rays_and_frame & 0x80u) != 0 ? 150.0 : 0.0;
  g_mirror = 1;
  const float3 light = GatherRayAt(origin, 0.0, R, 1u, sky, state, first_t, first_normal, 0xFFu, false, 0.0, 0u, false,
                                   emissive_cap, false, true);
  // Capture controls: isolate the remaining material, or mark geometry coverage.
  if (comparison == 2u || comparison == 3u || comparison == 6u) {
    const bool mark = g_water_support > 0.5 && (comparison == 6u || comparison == 2u);
    const uint value = f32tof16(mark ? min(65000.0, 1.0 / max(pre_exposure, 1e-10)) : 0);
    Out.Store4(off, uint4(value | (value << 16), value | (f32tof16(1.0) << 16), 0, 0));
    return;
  }
  // Without projected detail the last word carries a local shore weight.
  const uint shore = (rays_and_frame & 8u) == 0 && comparison != 5u ? f32tof16(ShoreWeight(g.w, dist)) : 0;
  if (first_t < 0.0) {
    const uint status = f32tof16(-1.0) << 16;
    Out.Store4(off, uint4(0, status, 0, shore));
    return;
  }
  const float3 rad = ThroughMist(origin, R, first_t, light, state);
  const float3 hit_point = origin + R * first_t;
  const float4 clip = hit_point.x * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP] +
                      hit_point.y * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1] +
                      hit_point.z * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2] +
                      ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 3];
  float z;
  // Projection is diagnostic only. The normal and frozen-cache paths never borrow scene colour.
  const float strength = comparison == 5u ? 52 : 0;
  const bool filter = true;
  const uint2 address = WaterProjection(clip, uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy), rect, strength, filter, z);
  const float3 c = clamp(rad, 0.0, 65000.0);
  const uint lo = f32tof16(c.r) | (f32tof16(c.g) << 16);
  const uint hi = f32tof16(c.b) | (f32tof16(z) << 16);
  Out.Store4(off, uint4(lo, hi, address.x, address.x ? address.y : shore));
}
