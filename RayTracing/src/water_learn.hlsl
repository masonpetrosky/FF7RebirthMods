// Reuse the probes' spare texture table for G-buffer C at the opaque composite.
// SPDX-License-Identifier: MIT
#define NO_SCENE_PIXELS 1
#define WATER_MATERIAL 1
#include "probes_common.hlsli"
Texture2D<float4> WaterBase : register(t13);

[numthreads(8, 8, 1)] void LearnWater(uint3 id : SV_DispatchThreadID) {
  if (!ProbesWork()) return;
  const uint frame = rays_and_frame >> 16;
  const uint2 local = id.xy * 4 + uint2(frame & 3u, (frame >> 2) & 3u);
  if (any(local >= uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy))) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + local;
  const float z = Depth.Load(int3(pixel, 0));
  if (!(z > 0)) return;
  const float3 surface = SurfaceAt(pixel, z);
  const float3 delta = surface - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float d = length(delta);
  if (!(d > 0 && d < max_distance)) return;
  RayQuery<RAY_FLAG_NONE> q;
  if (!TraceCameraToNear(q, surface)) return;
  const uint instance = q.CommittedInstanceID();
  if (q.CommittedInstanceIndex() >= environment_instances || (instance & kAlphaNoRecord) != 0 ||
      abs(q.CommittedRayT() - d) > 3.0) return;
  const uint mesh = instance + q.CommittedGeometryIndex();
  if (mesh >= alpha_records || mesh < instance) return;
  const float3 n = GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1;
  if (!(dot(n,n) > 0.8 && dot(n,delta) < 0)) return;
  const float3 base = saturate(WaterBase.Load(int3(pixel, 0)).rgb);
  const float3 diffuse = base * (1 - saturate(GBufferB.Load(int3(pixel, 0)).r));
  const float3 world = surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const bool legacy = (rays_and_frame & 1u) != 0;
  const uint2 address = WaterKey(world, legacy ? mesh + 1u : 0u);
  const uint cell = address.x, key = address.y;
  const uint next = WaterStamp(samples_pitch, key);
  uint prev, winner;
  WorkBuf.InterlockedOr(cell, 0, prev);
  if (!WaterCanClaim(prev, next, legacy) || next == 0) return;
  WorkBuf.InterlockedCompareExchange(cell, prev, next, winner);
  if (winner != prev) return;
  const uint3 old = WorkBuf.Load3(cell + 4);
  float3 colour = sqrt(diffuse), normal = normalize(n);
  const bool active = prev && WaterAge(next, prev) < kWaterLifetime;
  const float3 offset = WaterLocal(world);
  uint plane = WaterPlane(offset, normal);
  if (active && old.x == key) {
    const float3 previous = UnpackWaterRGB(old.z) * 2 - 1;
    const float agreement = dot(previous, normal);
    if (!legacy || agreement > 0.4) {
      const uint old_plane = WaterPlaneBits(old.yz);
      const float trust = WaterPlaneTrust(offset, previous, old_plane);
      const float weight = legacy ? 0.125 : 0.0625 * smoothstep(0.25, 0.75, agreement) * trust;
      plane = old_plane;
      normal = normalize(lerp(previous, normal, weight));
      colour = lerp(UnpackWaterRGB(old.y), colour, weight);
    }
  }
  WorkBuf.Store3(cell + 4, uint3(key, PackWaterRGB(colour) | (plane << 30),
                                PackWaterRGB(normal * 0.5 + 0.5) | ((plane >> 2) << 30)));
}
