// Ray-traced water reflections (WaterReflectCS), on the probes' root signature:
// Reads WaterDepth (t0, R32_FLOAT reversed-Z from WaterGbufPS) and WaterGbuf (t1, R16G16B16A16_FLOAT world-space
// reflection vector R from WaterGbufPS), traces 1 coherent ray per water pixel against our TLAS (environment +
// characters/props) lit by sun, lamps, cascades and emissives, and writes half4(radiance, alpha) into Out (u1,
// ByteAddressBuffer: word 0 = pitch, pixel data from byte 16 at 8 bytes/pixel).
// On geometry hit: alpha = 1.0 (linear nits). On sky miss: alpha = 0.0 so the water shader's log-space cubemap blend
// seamlessly keeps the game's sunset sky, cubemap and sun glints.
// SPDX-License-Identifier: MIT

#define BOUNCE_EMISSIVE_READ 1
#include "probes_common.hlsli"

[numthreads(8, 8, 1)] void WaterReflect(uint3 id : SV_DispatchThreadID) {
  if (id.x == 0 && id.y == 0) Out.Store(0, out_pitch);
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint off = 16u + (pixel.y * out_pitch + pixel.x) * 8u;

  if (Fit.Load(0) != 0) {
    Out.Store2(off, uint2(0, 0));
    return;
  }

  const float water_z = Depth.Load(int3(pixel, 0));
  if (!(water_z > 0.0)) {
    Out.Store2(off, uint2(0, 0));
    return;
  }

  const float4 g = GBufferA.Load(int3(pixel, 0));
  const float r_len = length(g.xyz);
  if (!(r_len > 1e-4)) {
    Out.Store2(off, uint2(0, 0));
    return;
  }
  const float3 R = g.xyz / r_len;

  const float3 surf = SurfaceAt(pixel, water_z);
  const float3 cam = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 to_cam = cam - surf;
  const float dist = length(to_cam);
  const float3 v = dist > 1e-4 ? to_cam / dist : float3(0, 0, 1);
  const float bias = max(2.0, normal_bias + normal_scale * dist);
  const float3 origin = surf + v * bias;

  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x5741u)));
  float first_t = -1.0;
  float3 first_normal = -R;
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  const float emissive_cap = (rays_and_frame & 0x80u) != 0 ? 150.0 : 0.0;
  const float3 rad = GatherRayAt(origin, 0.0, R, 1u, sky, state, first_t, first_normal, 0xFFu, false, 0.0, 0u, false,
                                 emissive_cap, false, true);
  if (first_t < 0.0) {
    Out.Store2(off, uint2(0, 0));
    return;
  }
  const float3 c = clamp(rad, 0.0, 65000.0);
  const uint lo = f32tof16(c.r) | (f32tof16(c.g) << 16);
  const uint hi = f32tof16(c.b) | (f32tof16(1.0) << 16);
  Out.Store2(off, uint2(lo, hi));
}
