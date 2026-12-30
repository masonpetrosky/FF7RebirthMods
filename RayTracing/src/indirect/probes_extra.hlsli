// SPDX-License-Identifier: MIT
// Included by probes.hlsl for PROBE_PIXEL_EXTRA.

#ifndef GATHER_HITS
#define GATHER_HITS 2
#endif
#include "indirect/pixel_lists.hlsli"
#if GATHER_CACHED
#include "lighting/far_light.hlsli"
#endif
// Compacted pass 2 of PixelLight. Pack the two sample rates from opposite
// ends of the list, with at most one wave straddling the boundary.
[numthreads(64, 1, 1)] void PixelLightExtra(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint2 rect_size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint max_pixels = rect_size.x * rect_size.y;
  const uint idx = (group.y * kPixelExtraGroupsWide + group.x) * 64 + lane;
  const uint2 counts = WorkBuf.Load2(kPixelListCountAt);
  const uint detail_count = min(counts.x, max_pixels);
  const uint total = min(detail_count + counts.y, max_pixels);
  if (idx >= total) return;
  const uint slot = idx < detail_count ? idx : (max_pixels - 1u - (idx - detail_count));
  const uint packed = WorkBuf.Load(kPixelListAt + slot * 4);
  const uint2 id = uint2(packed & 0x7FFFu, (packed >> 15) & 0x7FFFu);
  const uint channel = (packed >> 30) & 1u;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id;
  const float device_z = Depth.Load(int3(pixel, 0));
  SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
#if GATHER_CACHED
  if (channel != 0) s = CharacterRays(s, pixel, normal_bias, normal_scale);
#endif
  const float3 sky = BounceSky();
  const uint frame = rays_and_frame >> 16;
  const uint character_rays = (rays_and_frame >> 8) & 15u, reach_code = (rays_and_frame >> 12) & 7u;
#if GATHER_CACHED
  const uint rays = (idx < detail_count ? character_rays / 2 : character_rays) << ((out_pitch & kWarmCharacters) != 0 ? 1u : 0u);
#else
  const uint detail_rays = (samples_pitch >> 2) & 15u;
  const uint rays = channel == 0 && detail_rays > 0 ? detail_rays
                  : character_rays > 0              ? character_rays
                                                    : max(rays_and_frame & 0x7Fu, 1u);
#endif
  // Only moving characters (channel != 0) use reach=100 cm cascade far-field; static detail pixels share the
  // environment's reach=0 integrator so edges/rivets/poles never pick up the cascades' +33-73% indoor bias or outline
  // adjacent walls/floors.
  const float reach = channel != 0 && reach_code > 0 ? 25.0 * float(1u << (reach_code - 1)) : 0;
  const uint diag = (samples_pitch >> 16) & 0x3Fu;
  // The open directions apart (build 41, session 74: the faces blotched in motion, where RR keeps little history): with
  // the reach, m = max(far_samples, rays) directions over the hemisphere (RayDirectionStratified's lattice), each
  // traced to its first hit within the reach and, open, the far field at its end (FarFieldAt; no cascade there: the ray
  // traced on) give the open directions' light; `rays` of them, evenly through the lattice, are the traced rays, which
  // give what they meet within the reach (their open first hops add nothing there, look nothing up, and answer for
  // their direction); the others only ask whether their direction is open (FirstHopOpen). The same expectation as the
  // rays alone (E[open x far] + E[met x near]), the far field's noise (its direction, which directions are open) over
  // the many directions. samples_pitch bits 22-25, 4 directions each (0: the rays alone, as before).
  const uint far_samples = ((samples_pitch >> 22) & 15u) * 4u;
  const bool far_average = far_samples > 0 && reach > 0 && reach < max_distance && (diag & 8u) == 0;
  const bool white = (samples_pitch & 0x40u) != 0;  // tests (rr_white=1): each direction its own white noise
  // Contact shading: the first hop within the reach meets the characters and props too (build 49: the characters'
  // pixels by details bit 27; the detail pixels, environment pixels, by the environment's bit 26, build 48), so an arm
  // by the body, a seated person's thighs, a rivet by a boot are shaded by what is near; past the reach the far field
  // stays the environment's.
  const bool contact = (samples_pitch & (channel != 0 ? 0x8000000u : 0x4000000u)) != 0;
  const uint first_mask = contact ? kStatic | kDynamic : kStatic;
  const float3 ray_origin = SafeRayOrigin(s);
  float3 irradiance = 0;
  const float material = GBufferB.Load(int3(pixel, 0)).a;
  DayShow(EyeRaise(s.surface, s.normal, DynamicSurfaceKind(s.surface) != 0u, pixel.x * 0x8DA6B343u ^ pixel.y ^ rays_and_frame));
#if GATHER_CACHED
  // Trace the actual open and blocked directions in one pass. Use the path
  // integrator's cache for static hits. A moving wall can stand beyond the
  // static probes' one-metre lookup point. Check that segment in the same
  // visibility query.
  const uint start = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu)));
  const float moving_reach = contact ? kMovingReach : 0;
  const uint model = uint(round(material * 255.0)) & 15u;
  const bool body = channel != 0 && BodyPixel(int2(pixel), model);
  const float own_hair = HairOrFur(model, body) ? kOwnHair : 0.0;
  // The characters' light past their reach, for all the open rays at once (far_light.hlsli).
  bool at_once = reach > 0 && rays <= 32u;
  uint state = start;
  OpenWays ways = NoWays(rays);
  FarLight far_light = (FarLight)0;
  [loop] for (uint look = 0; look < 2; ++look) {
    [loop] for (uint i = 0; i < rays; ++i) {
      const float3 direction = RayDirectionNet(s, pixel, frame, i, firstbithigh(rays));
      float t;
      irradiance += GatherRaySharcFast(ray_origin, direction, sky, state, t, first_mask, true, 5.0, false,
                                       reach, moving_reach, body, at_once, own_hair);
      AddWay(ways, i, direction);
    }
    if (!at_once || ways.open == 0 || FarLightAt(s, ray_origin, reach, ways, far_light)) break;
    // No probe there knows it yet: the rays once more, each on to what it meets.
    at_once = false;
    state = start;
    irradiance = 0;
  }
  irradiance /= rays;
  if (at_once && ways.open != 0) {
    float3 far, unused;
    FarLightOn(s, pixel, frame, true, far_light, ways, false, model, far, unused);
    irradiance += far;
  }
#else
  if (far_average) {
    // Build 49 (the characters' contact: a body closes many of its own directions). The light is the open share times
    // the far field's mean over the open directions plus the closed share times what the closed ones meet, each part
    // estimated apart: n directions (details bits 28-31 over 4; 0: 2m) over the hemisphere (RayDirectionStratified's
    // lattice) ask whether they are open within the reach (any-hit rays, cheap beside the far field's exact lookups),
    // which gives both shares; then up to m of the open ones look up the far field, and up to `rays` of the closed ones
    // are traced for what they meet, each picked systematically through its kind from a random start. The same
    // expectation as build 41's (m directions, a fixed `rays` of them traced), whose closed share came from whether
    // those few met something: with the contact, the light's noise on skin doubled.
    const uint m = min(max(far_samples, rays), 60u);
    // Bits 28-31: n / 4 (0: 2m), at most 60 (RayDirectionStratified's lattices).
    const uint n = min(max((samples_pitch >> 28) != 0 ? (samples_pitch >> 28) * 4u : 2 * m, m), 60u);
    uint4 closed_bits = 0;
    uint closed = 0;
    [loop] for (uint j = 0; j < n; ++j) {
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      if (!FirstHopOpen(ray_origin, direction, reach, first_mask)) {
        closed_bits[j >> 5] |= 1u << (j & 31u);
        ++closed;
      }
    }
    uint4 open_bits = ~closed_bits;
    [unroll] for (uint w = 0; w < 4; ++w)
      open_bits[w] &= n >= (w + 1) * 32 ? 0xFFFFFFFFu : n > w * 32 ? (1u << (n - w * 32)) - 1 : 0u;
    const uint opened = n - closed;
    uint pick_state = Hash(pixel.x * 0x6C8E9CF5u ^ Hash(pixel.y * 0x7FEB352Du ^ Hash(frame * 0x846CA68Bu)));
    float3 far_sum = 0;
    const uint looked = min(m, opened);
    const float far_start = looked < opened ? Random(pick_state) : 0;
    [loop] for (uint t = 0; t < looked; ++t) {
      const uint j = NthSetBit(open_bits, looked < opened ? min(uint((float(t) + far_start) * float(opened) / float(m)),
                                                                 opened - 1)
                                                          : t);
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      float3 far;
      if (!FarFieldAt(ray_origin, direction, reach, far)) {  // no cascade there: traced on, as GatherRayAt does
        uint state = Hash(pixel.x * 0x9E3779B9u ^ Hash(pixel.y * 0x85EBCA6Bu ^ Hash(frame * 0xC2B2AE35u ^ (j + 0xFA4Bu))));
        float first_t;
        float3 first_normal;
        far = GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, kStatic, true, 0,
                          diag & 15u);
      }
      far_sum += far;
    }
    float3 near_sum = 0;
    const uint traced = min(rays, closed);
    const float near_start = traced < closed ? Random(pick_state) : 0;
    [loop] for (uint t = 0; t < traced; ++t) {
      const uint j = NthSetBit(closed_bits, traced < closed ? min(uint((float(t) + near_start) * float(closed) /
                                                                       float(rays)),
                                                                  closed - 1)
                                                            : t);
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame ^ 0xFA4Bu, j)
                                     : RayDirectionStratified(s, pixel, frame ^ 0xFA4Bu, j, n);
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(j ^ 0x7A11u))));
      float first_t;
      float3 first_normal;
      g_far_elsewhere = true;
      g_dynamic_ends = true;
      near_sum += GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, first_mask, true,
                              reach, diag & 15u);
      g_far_elsewhere = false;
      g_dynamic_ends = false;
    }
    const float shut = float(closed) / float(n);
    irradiance = (looked > 0 ? far_sum / float(looked) : 0) * (1 - shut) +
                 (traced > 0 ? near_sum / float(traced) : 0) * shut;
  } else {
    [loop] for (uint i = 0; i < rays; ++i) {
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i ^ 0x7A11u))));
      float first_t;
      float3 first_normal;
      // The pixel's rays spread over the hemisphere (build 40, session 73: the faces' dots); samples_pitch's bit 6
      // (tests, rr_white=1): each its own white noise, as before.
      const float3 direction = white ? RayDirectionWhite(s, pixel, frame, i) : RayDirectionStratified(s, pixel, frame, i, rays);
      irradiance += GatherRayAt(ray_origin, 0, direction, GATHER_HITS, sky, state, first_t, first_normal, first_mask,
                                true, reach, diag & 15u);
    }
    irradiance /= rays;
  }
#endif
  EnvironmentIrradianceB[pixel] = ShownDiffuse(irradiance * pre_exposure);
}
