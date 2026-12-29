// Light through hair (docs/recon.md, "Hair under our lights"). The game builds hair from layers of cut-out cards, a lock
// of strands on each. A shadow ray from hair that stops at the first card turns the strands black or lit one by one,
// and a start far enough out to miss the cards round it (8 cm until 2026-12-24) loses all the shade a head of hair
// casts on itself. Here each card on the way takes a share of the light and the ray goes on, so hair darkens with its
// depth. For direct sun reaching skin or eyes, use the lock's actual coverage instead: the holes pass all light,
// the dense parts little and fine strands in between their own fraction. Other solid hits stop the ray. Of a
// character's other cut-out sections fur, brows, lashes and stubble are strands too, and cloth (a hood, a coat with a
// frayed hem) is solid: alpha.hlsli's StrandsAt.
// Include after alpha.hlsli and scene_rays.hlsli. For the pixels of a body (surface_rays.hlsli's BodyPixel).
// SPDX-License-Identifier: MIT
#ifndef FF7RT_HAIR_LIGHT_HLSLI
#define FF7RT_HAIR_LIGHT_HLSLI

// HairWord (hair_light.hpp): how far toward the light a hair pixel's shadow ray starts, in 1/20 cm (bits 0-7), and the
// share of the light one card lets past, in 255ths (bits 16-23; the ambient occlusion's trace mask has it there too).
float HairLets(uint word) { return float((word >> 16) & 0xFFu) * (1.0 / 255.0); }

// The start of a hair pixel's ray toward a light, `farther` more than the word's cm toward it.
float3 HairRayOrigin(float3 surface, float3 to_light, float farther, uint word) {
  return surface + to_light * (float(word & 0xFFu) * 0.05 + farther);
}

// Whether a light stands behind the head that a hair pixel is on, `out_of_head` its G-buffer D as stored. The game's
// shading leaves (1 - (D.L)^2)^24 of a light there (direct_light.hlsli, GameHairTerms), from here on less than 0.2%:
// no ray through the whole head of hair is worth that. A quarter of all directions.
bool BehindHead(float3 out_of_head, float3 to_light) {
  const float3 d = out_of_head * 2 - 1;
  return dot(d, to_light) < -0.48 * length(d);
}

static const float kHairDark = 1.0 / 32.0;  // less light than this left: none, and the ray ends

// Traces `ray` with `query` (its flags say which solid hit it keeps, as TraceScene's) and returns the share of the light
// the cards it crosses let past, the farthest of them `farthest` cm along it. The query's committed hit is what is
// solid. `reach`: the ambient occlusion's, whose occluders count the less the farther they are (cm; 0: a light's, whose
// don't).
template <typename Query>
float TraceThroughHair(inout Query query, RayDesc ray, uint mask, float lets, float reach, out float farthest,
                       bool coverage = false) {
  float share = 1.0;
  farthest = 0.0;
  query.TraceRayInline(Scene, reach > 0 ? 0u : kAsDrawn, mask, ray);  // (occlusion: ao.hlsl)
  while (query.Proceed()) {
    if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
    const CutOut cut = CutOutAt(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                                query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(), coverage);
    if (!cut.texel.kept) continue;
    if (!StrandsAt(query.CandidateInstanceContributionToHitGroupIndex(), cut.clothes && cut.texel.whole)) {
      query.CommitNonOpaqueTriangleHit();  // (a hood, leaves, a prop: draw_geometry.hlsl)
      continue;
    }
    farthest = max(farthest, query.CandidateTriangleRayT());
    const float t = reach > 0 ? query.CandidateTriangleRayT() / reach : 0.0;
    const float opacity = cut.hair_opacity >= 0 ? cut.hair_opacity : 1.0 - lets;
    share *= 1.0 - opacity * saturate(1.0 - t * t);
    if (share < kHairDark) {
      share = 0.0;
      if (!(reach > 0)) query.Abort();  // (occlusion: something solid may yet be found before these cards)
    }
  }
  return share;
}

// The share of a light's light that `ray` brings to a pixel of a body.
float LightThroughHair(RayDesc ray, uint mask, float lets, bool coverage = false) {
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  float farthest;
  const float share = TraceThroughHair(query, ray, mask, lets, 0.0, farthest, coverage);
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT || (share > 0 && ThroughCrack(ray, mask)) ? 0.0 : share;
}

// How open the way is that the ambient occlusion's ray goes from a pixel of a body, `reach` cm at the most: what is
// solid by the square of its distance, and the cards before it. A ray does not meet things in the order of their
// distance, so where it came by a card beyond the solid thing first, it goes again, as far as that.
float OpenThroughHair(RayDesc ray, uint mask, float lets, float reach) {
  RayQuery<RAY_FLAG_NONE> query;
  float farthest;
  float share = TraceThroughHair(query, ray, mask, lets, reach, farthest);
  if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return share;
  const float t = query.CommittedRayT();
  if (farthest > t) {
    ray.TMax = t;
    RayQuery<RAY_FLAG_NONE> nearer;
    share = TraceThroughHair(nearer, ray, mask, lets, reach, farthest);
  }
  return share * saturate(t * t / (reach * reach));
}

#endif
