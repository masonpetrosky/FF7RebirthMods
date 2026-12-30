// Where the rays of a view's pixels start (src/lighting/surface_rays.hlsli, SurfaceRaysAt and OverOurs) once the view's lifts are
// found (src/indirect/ray_lift.hlsl), for tests/ray_lift.hpp: of each pixel the drawn surface's point, the place its rays start
// over, and the one the sun's and the lamps' do, who have the G-buffer's normal at hand; twelve floats.
// SPDX-License-Identifier: MIT

#include "../src/gpu/view_layout.h"

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
RWByteAddressBuffer Out : register(u0);
RWByteAddressBuffer Fit : register(u3);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  uint alpha_records;
  uint alpha_uv_slots;
  uint alpha_mask_slots;
};

#include "../src/lighting/alpha.hlsli"
#include "../src/lighting/scene_rays.hlsli"
#define FF7RT_PIXEL_MARKS Fit
#include "../src/lighting/surface_rays.hlsli"

[numthreads(8, 8, 1)] void Main(uint3 id : SV_DispatchThreadID) {
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= size.x || id.y >= size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint at = (id.y * size.x + id.x) * 48;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) {
    Out.Store4(at, 0);
    Out.Store4(at + 16, 0);
    Out.Store4(at + 32, 0);
    return;
  }
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  Out.Store4(at, asuint(float4(surface, 1)));
  Out.Store4(at + 16, asuint(float4(SurfaceRaysAt(pixel, device_z, 0, 0).over, 1)));
  Out.Store4(at + 32, asuint(float4(OverOurs(int2(pixel), surface, normal), 1)));
}
