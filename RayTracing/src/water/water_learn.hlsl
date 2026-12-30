// Reuse the probes' spare texture table for G-buffer C at the opaque composite.
// SPDX-License-Identifier: MIT
#define NO_SCENE_PIXELS 1
#define WATER_MATERIAL 1
#include "indirect/probes_common.hlsli"
#include "water/water_update.hlsli"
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
  UpdateWaterCell(WorkBuf, address, samples_pitch, WaterLocal(world), n, diffuse, legacy);
}
