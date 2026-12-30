// What src/lighting/light_shape.hlsli reads off a probe's texels and makes of it, for tests/light_shape.hpp's lights: four at a
// time, one in each channel.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"
cbuffer View : register(b0) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // (nothing here reads them)
};
#include "lighting/octahedron.hlsli"
#include "lighting/light_shape.hlsli"
#include "gpu/view_point.hlsli"

struct Query {
  float4 texels[36];  // the light on a surface facing each texel's way (nits)
  float4 other[36];   // and at the next probe
  float3 normal;
  float roughness;
  float3 view;
  float between;      // how far the point is on the way to that probe, 0 to 1
  float4 strand;
  float4 out_of_head;
};
StructuredBuffer<Query> Queries : register(t0);
// Of each query: the light's mean, the length of its first order, its second order; the light on a surface facing the
// normal, through the surface's lobe, off the strand; between the two probes the length and the light off the strand;
// the normal as it is seen from behind it, with how much of itself it stays seen from before it (view_point.hlsli); and
// off the strand again, between the two where both see the place badly.
RWStructuredBuffer<float4> Answers : register(u0);
static const uint kAnswers = 10;
static const float kBadly = 1e-11;  // (what the eight probes' weights go down to)

[numthreads(1, 1, 1)] void Main(uint id : SV_DispatchThreadID) {
  const Query q = Queries[id];
  ShapeSums here = (ShapeSums)0, there = (ShapeSums)0;
  for (uint i = 0; i < 36; ++i) {
    const float3 d = TexelDirection(uint2(i % 6, i / 6), 6);
    ShapeAdd(here, d, q.texels[i]);
    ShapeAdd(there, d, q.other[i]);
  }
  const LightShape light = ShapeOf(here);
  float3 middle;
  float cosine;
  GgxLobe(q.roughness, q.normal, q.view, middle, cosine);
  ShapeBlend blend = (ShapeBlend)0, faint = (ShapeBlend)0;
  BlendShape(blend, light, 1 - q.between);
  BlendShape(blend, ShapeOf(there), q.between);
  BlendShape(faint, light, kBadly * (1 - q.between));
  BlendShape(faint, ShapeOf(there), kBadly * q.between);
  const LightShape between = BlendedShape(blend);
  const float4 answers[kAnswers] = {light.mean,
                                    ShapeLength(light),
                                    light.second,
                                    ShapeOnSurface(light, q.normal),
                                    LightThroughLobe(light, middle, cosine),
                                    LightOffStrand(light, q.strand.xyz, q.view, q.out_of_head.xyz),
                                    ShapeLength(between),
                                    LightOffStrand(between, q.strand.xyz, q.view, q.out_of_head.xyz),
                                    float4(SeenNormal(q.normal, -q.view), dot(SeenNormal(q.normal, q.view), q.normal)),
                                    LightOffStrand(BlendedShape(faint), q.strand.xyz, q.view, q.out_of_head.xyz)};
  for (uint k = 0; k < kAnswers; ++k) Answers[id * kAnswers + k] = answers[k];
}
