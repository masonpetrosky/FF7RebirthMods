// Stage 5's light where a ray ends (docs/plan.md, stage 5, "Step 2"), shared by our pass (gi.hlsl, Light and Calibrate)
// and the tests' reference (tests/gi_reference.hlsl):
//   - the sky: a uniform radiance over the upper hemisphere (its colour and level the bake's, gi.hlsl's Calibrate and
//     Level: the game has no sky light of its own, and its fallback environment cube is a capture of the town, not the
//     sky); a ray that escapes the scene below the horizon sees kGroundShare of it (distant ground; rare where the
//     scene is whole);
//   - a hit's normal: an environment triangle's own from its three positions in the soup (36 bytes a triangle at its
//     UV slot: the soup and the UV soup run in step, capture_manager.cpp), turned by the instance's object-to-world; a
//     character's or prop's (not in the soup) the face toward the ray, until their geometry is read;
//   - a hit's radiance: its albedo (albedo.hlsli) x the sun's irradiance there / pi, the sun seen through one shadow ray
//     toward it (the casters, the alpha test), started off the hit by the bias its distance from the camera gives.
// Include after alpha.hlsli, albedo.hlsli and scene_rays.hlsli; the includer declares, before including:
//   ByteAddressBuffer Soup;        // the environment's triangles: three float3 positions each, mesh space
//   uint environment_instances;    // the TLAS's first character or prop instance (the environment's come first)
//   uint soup_triangles;           // Soup's size in triangles
//   float3 sun_color;              // the sun's DeferredLightUniforms Color: its irradiance facing it, lux
//   float3 to_sun;                 // its Direction (toward the sun), normalized
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PROBES_COMMON_HLSLI
// Sky calibration and the reference integrator need the unmodified physical input.
float3 BounceSun() { return sun_color; }
#endif

static const uint kGiCasters = 0x01;  // InstanceMask bit of what casts shadows (draws.hpp)
static const float kGroundShare = 0.5;  // the sky's radiance a ray sees below the horizon (Kalm's bake: about 0.7)

// The sky's radiance in direction `d` at level 1 (the sky's colour times this is the radiance).
float SkyShare(float3 d) { return d.z >= 0 ? 1.0 : kGroundShare; }

// A committed hit's normal, translated world, facing back along the ray `direction`: its triangle's, of the scenery,
// the props and the characters alike (until 2026-12-27 of the scenery alone: the carpet of the ship's hall is a prop, and
// a ray from the wall lit it as if it stood upright). Toward the ray's start where the triangle is not known, and on
// a character's strands: their cards lie any way.
template <typename Query>
float3 HitNormal(inout Query query, float3 direction) {
  float3 n = -direction;
  const uint instance_id = query.CommittedInstanceID(), geometry = query.CommittedGeometryIndex();
  const uint index = instance_id + geometry, primitive = query.CommittedPrimitiveIndex();
  if ((instance_id & kAlphaNoRecord) == 0 && index < alpha_records && index >= instance_id) {
    const uint2 record = Records.Load2(index * 8);
    const uint slot = (record.x & kAlphaSoupSlot) + primitive;
    const bool strands = (record.y >> 30) == 3 && (record.x & kAlphaClothes) == 0 &&
                         query.CommittedInstanceIndex() >= environment_instances &&
                         (query.CommittedInstanceContributionToHitGroupIndex() & 1u) != 0;
    if (slot < soup_triangles && slot >= primitive && !strands) {
      const float3x4 m = query.CommittedObjectToWorld3x4();
      const float3 v0 = mul(m, float4(asfloat(Soup.Load3(slot * 36)), 1));
      const float3 v1 = mul(m, float4(asfloat(Soup.Load3(slot * 36 + 12)), 1));
      const float3 v2 = mul(m, float4(asfloat(Soup.Load3(slot * 36 + 24)), 1));
      const float3 c = cross(v1 - v0, v2 - v0);
      if (dot(c, c) > 1e-20) n = normalize(c);
    }
  }
  return dot(n, direction) > 0 ? -n : n;
}

// Whether the sun is seen from a hit at `hit` with normal `n`: one shadow ray toward it, started `bias` (cm) off the
// hit, against the instances `mask` selects; none where the level's shadow map has the place in shade, by what our
// scene may not have seen (probes_common.hlsli's passes).
bool SunSeen(float3 hit, float3 n, float bias, uint mask) {
#ifdef FF7RT_PROBES_COMMON_HLSLI
  if ((probe_flags & kLevelMap) != 0 && LevelShade(hit, n, to_sun) >= 0.5) return false;
#endif
  RayDesc shadow;
  shadow.Origin = hit + n * bias;
  shadow.Direction = to_sun;
  shadow.TMin = 0;
  shadow.TMax = 1e7;  // 100 km
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> sun;
  TraceScene(sun, shadow, mask);
  return sun.CommittedStatus() != COMMITTED_TRIANGLE_HIT;
}

// The radiance leaving a committed hit toward the ray's start (nits): its albedo x the sun's irradiance there / pi.
// `hit` the hit's point, `bias` (cm) how far off the hit the shadow ray starts; `n` gets the hit's normal (HitNormal).
template <typename Query>
float3 HitRadiance(inout Query query, float3 direction, float3 hit, float bias, out float3 n) {
  n = HitNormal(query, direction);
  const float facing = dot(n, to_sun);
  if (facing <= 0 || !SunSeen(hit, n, bias, kGiCasters)) return 0;
  const float3 albedo = HitAlbedo(query.CommittedInstanceID(), query.CommittedGeometryIndex(),
                                  query.CommittedPrimitiveIndex(), query.CommittedTriangleBarycentrics());
  return albedo * BounceSun() * (facing / 3.14159265);
}

// For the tests' path tracer (path_trace.hlsli): the sun's irradiance at a hit over pi (its shadow ray against the
// instances `mask` selects), the hit's normal and its albedo (looked up whether the sun is seen or not: what other light
// bounces off).
template <typename Query>
float3 HitSunOverPi(inout Query query, float3 direction, float3 hit, float bias, uint mask, out float3 n,
                    out float3 albedo) {
  n = HitNormal(query, direction);
  albedo = HitAlbedo(query.CommittedInstanceID(), query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex(),
                     query.CommittedTriangleBarycentrics());
  const float facing = dot(n, to_sun);
  if (facing <= 0 || !any(BounceSun() > 0) || !SunSeen(hit, n, bias, mask)) return 0;
  return BounceSun() * (facing / 3.14159265);
}

template <typename Query>
float3 HitRadiance(inout Query query, float3 direction, float3 hit, float bias) {
  float3 n;
  return HitRadiance(query, direction, hit, bias, n);
}
