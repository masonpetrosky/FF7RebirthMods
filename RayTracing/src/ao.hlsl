// Stage 3: ray-traced ambient occlusion (docs/plan.md, "Stage 3"). Per pixel `ray_count` cosine-weighted rays from the
// depth's surface point (offset along G-buffer A's normal as the sun's rays are) to at most `radius`; a hit at t
// occludes with weight 1 - (t / radius)^2; the AO is 1 minus the rays' mean weight (1: nothing within the radius).
// Directions: the R2 sequence over ray index `frame * ray_count + i`, rotated per pixel (Cranley-Patterson), so frames
// and rays together cover the hemisphere evenly. The sky is 1. Masked materials keep their holes (alpha.hlsli).
// Bindings as sun_shadow.hlsl's compute form (its offline root signature): the table t0-t2, the scene and the alpha
// test's buffers t3-t6, Out u0, View b1; the constants b0 space99.
// SPDX-License-Identifier: MIT

#include "view_layout.h"

Texture2D<float> Depth : register(t0);        // the scene depth's depth plane (reverse Z)
Texture2D<float4> GBufferA : register(t1);    // world normal * 0.5 + 0.5 (hair: its tangent)
Texture2D<float4> GBufferB : register(t2);    // alpha: the shading model in its low four bits (of 255)
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Records : register(t4);     // alpha.hlsli
ByteAddressBuffer UvSoup : register(t5);
ByteAddressBuffer Masks : register(t6);
RWByteAddressBuffer Out : register(u0);       // Trace: a float a pixel, out_pitch pixels a row

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {
  float normal_bias;    // cm
  float normal_scale;   // per cm of distance from the camera
  uint rays_and_frame;  // rays a pixel (low 16 bits), the frame (high 16 bits: the sequence's start)
  float radius;         // cm
  uint out_pitch;       // pixels per row in Out
  uint alpha_records;   // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
};

#include "alpha.hlsli"

static const uint kCasters = 0x01;  // InstanceMask bit of what casts (draws.hpp)
static const uint kHair = 7;        // Unreal's shading model of hair (G-buffer B)
static const float kPi = 3.14159265;

float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD] +
                   ndc.y * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 1] +
                   device_z * ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 2] +
                   ViewRows[FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 3];
  return h.xyz / h.w;
}

uint Hash(uint x) {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// An orthonormal basis around n (Duff et al. 2017).
void Basis(float3 n, out float3 t, out float3 b) {
  const float s = n.z >= 0 ? 1.0 : -1.0;
  const float a = -1.0 / (s + n.z), c = n.x * n.y * a;
  t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
  b = float3(c, s + n.y * n.y * a, -n.y);
}

// The translated-world point of a pixel of the view rect at its depth.
float3 SurfaceAt(int2 pixel, float device_z) {
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  return Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
}

// The surface's geometric normal from the depth of its neighbours (each axis: the side nearer in depth, so a
// silhouette's background is not taken), toward the camera; the shading normal when the neighbours give none.
float3 GeometricNormal(int2 pixel, float device_z, float3 surface, float3 shading, float3 to_camera) {
  const int2 limit = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy + ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy) - 1;
  float3 axis[2];
  [unroll] for (uint a = 0; a < 2; ++a) {
    const int2 step = a == 0 ? int2(1, 0) : int2(0, 1);
    const int2 p0 = clamp(pixel - step, int2(ViewRows[FF7RT_ROW_RECT_MIN].xy), limit);
    const int2 p1 = clamp(pixel + step, int2(ViewRows[FF7RT_ROW_RECT_MIN].xy), limit);
    const float z0 = Depth.Load(int3(p0, 0)), z1 = Depth.Load(int3(p1, 0));
    axis[a] = abs(z1 - device_z) < abs(device_z - z0) ? SurfaceAt(p1, z1) - surface : surface - SurfaceAt(p0, z0);
  }
  const float3 n = cross(axis[0], axis[1]);
  if (!(dot(n, n) > 1e-12)) return shading;
  const float3 g = normalize(n);
  return dot(g, to_camera) < 0 ? -g : g;
}

// The AO at a pixel of the view rect (1: unoccluded or the sky).
float AmbientOcclusion(uint2 pixel) {
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return 1;  // reverse Z: the sky
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float3 surface = Unproject(float2(uv.x * 2 - 1, 1 - uv.y * 2), device_z);
  const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
  const float distance = length(to_camera);
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
  // Hair's G-buffer holds its tangent: its hemisphere faces the camera.
  float3 normal = model == kHair ? to_camera / max(distance, 1e-3)
                                 : normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  if (dot(normal, to_camera) < 0) normal = -normal;  // a back face seen (two-sided foliage): its viewer's side
  // The rays spread around the shading normal (normal maps), but start off the geometric surface and never go below
  // it: a normal map tilts the hemisphere into the mesh (wicker, cobbles), whose own triangles would occlude it.
  const float3 geometric = GeometricNormal(int2(pixel), device_z, surface, normal, to_camera);
  // Our BLASes hold the finest LOD, the game draws coarser ones far off: the start is lifted along the geometric
  // normal by the bias, and a hit nearer than it again is the surface itself.
  const float bias = normal_bias + normal_scale * distance;
  const float3 origin = surface + geometric * bias;
  float3 tangent, bitangent;
  Basis(normal, tangent, bitangent);
  const uint rays = rays_and_frame & 0xFFFFu, first = (rays_and_frame >> 16) * rays;
  const uint h = Hash(pixel.x * 0x9E3779B9u ^ Hash(pixel.y + 0x632BE5ABu));
  const float2 rotation = float2(h & 0xFFFFu, h >> 16) / 65536.0;
  float occlusion = 0;
  for (uint i = 0; i < rays; ++i) {
    const float n = float(first + i);
    const float2 u = frac(rotation + 0.5 + n * float2(0.7548776662, 0.5698402910));  // R2
    const float phi = 2 * kPi * u.x, r = sqrt(u.y);
    const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1 - u.y)));
    RayDesc ray;
    ray.Origin = origin;
    float3 direction = normalize(local.x * tangent + local.y * bitangent + local.z * normal);
    const float below = dot(direction, geometric);
    if (below < 0) direction -= 2 * below * geometric;  // mirrored above the geometric surface
    ray.Direction = direction;
    ray.TMin = bias;
    ray.TMax = radius;
    RayQuery<RAY_FLAG_NONE> query;  // the nearest hit: its distance weighs the occlusion
    query.TraceRayInline(Scene, RAY_FLAG_NONE, kCasters, ray);
    while (query.Proceed()) {
      if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
          EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                           query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics()))
        query.CommitNonOpaqueTriangleHit();
    }
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
      const float t = query.CommittedRayT() / radius;
      occlusion += saturate(1 - t * t);
    }
  }
  return 1 - occlusion / max(rays, 1u);
}

[numthreads(8, 8, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (id.x >= rect_size.x || id.y >= rect_size.y) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  Out.Store((id.y * out_pitch + id.x) * 4, asuint(AmbientOcclusion(pixel)));
}
