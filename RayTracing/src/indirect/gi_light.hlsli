// The light where a ray ends, shared by our passes and the tests' path tracer (tests/gi_reference.hlsl):
//   - the sky: its colour, its level and how it leans toward the sun are sky.hpp's (the game has no sky light of its own,
//     and its fallback environment cube is a capture of the town, not the sky); a ray that
//     escapes below the horizon can see distant ground lit by that sky if the ground is out in the open;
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

#ifdef FF7RT_PROBES_COMMON_HLSLI
float3 HowSkyLies() { return asfloat(SkyLevelIn.Load3(16)); }  // (sky_level.hlsli)
#else
// (The tests' path tracer.)
float3 BounceSun() { return sun_color; }
float3 HowSkyLies() { return sky_spread; }
#endif

static const uint kGiCasters = 0x01;  // InstanceMask bit of what casts shadows (draws.hpp)

// The sky's radiance in direction `d` at level 1 (the sky's colour times this is the radiance).
// A miss below the horizon stands for open ground beyond the level. An unfinished shaft can also
// lead out of the level. In the Mythril Mine this lit the rock and boots from underneath. Test for
// a solid roof well along the escaping ray. The sample needs to be outside an ordinary room:
// at 6 m it can still be inside when the ray is going out through a window (probe_memory).
// At 24 m the window passes and the mine shaft is still covered. Only the opaque level counts:
// leaves, moving characters and props must not switch the distant ground on and off.
float SkyShare(RayDesc ray) {
  const float3 lies = HowSkyLies();
  if (ray.Direction.z >= 0) return 1 + dot(ray.Direction.xy, lies.xy);
  if (!(lies.z > 0)) return 0;

  RayDesc up;
  up.Origin = ray.Origin + ray.Direction * 2400.0;  // cm
  up.Direction = float3(0, 0, 1);
  up.TMin = 0.5;
  up.TMax = 10000.0;
  RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> roof;
  roof.TraceRayInline(Scene, RAY_FLAG_NONE, 0x02u, up);  // kStatic
  roof.Proceed();
  return roof.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0 : lies.z;
}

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
  return sun.CommittedStatus() != COMMITTED_TRIANGLE_HIT && !ThroughCrack(shadow, mask);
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
