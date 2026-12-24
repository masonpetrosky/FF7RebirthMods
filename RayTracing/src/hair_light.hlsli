// Light through hair (docs/recon.md, "Hair under our lights"). The game builds hair from layers of cut-out cards, a lock
// of strands on each. A shadow ray from hair that stops at the first card turns the strands black or lit one by one,
// and a start far enough out to miss the cards round it (8 cm until 2026-12-24) loses all the shade a head of hair
// casts on itself. Here each card on the way takes a share of the light and the ray goes on, so hair darkens with its
// depth, and the skin and the eyes under it with the strands over them; anything else in the way blocks it whole. A
// character's cut-out sections are its hair, fur and lashes.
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

static const float kHairDark = 1.0 / 32.0;  // less light than this left: none, and the ray ends

// Traces `ray` with `query` (its flags say which solid hit it keeps, as TraceScene's) and returns the share of the light
// the cards it crosses let past, the farthest of them `farthest` cm along it. The query's committed hit is what is
// solid. `reach`: the ambient occlusion's, whose occluders count the less the farther they are (cm; 0: a light's, whose
// don't).
template <typename Query>
float TraceThroughHair(inout Query query, RayDesc ray, uint mask, float lets, float reach, out float farthest) {
  float share = 1.0;
  farthest = 0.0;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, mask, ray);
  while (query.Proceed()) {
    if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE ||
        !EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                          query.CandidateTriangleBarycentrics()))
      continue;
    if ((query.CandidateInstanceContributionToHitGroupIndex() & 1u) == 0) {  // (leaves, a prop: draw_geometry.hlsl)
      query.CommitNonOpaqueTriangleHit();
      continue;
    }
    farthest = max(farthest, query.CandidateTriangleRayT());
    const float t = reach > 0 ? query.CandidateTriangleRayT() / reach : 0.0;
    share *= 1.0 - (1.0 - lets) * saturate(1.0 - t * t);
    if (share < kHairDark) {
      share = 0.0;
      if (!(reach > 0)) query.Abort();  // (occlusion: something solid may yet be found before these cards)
    }
  }
  return share;
}

// The share of a light's light that `ray` brings to a pixel of a body.
float LightThroughHair(RayDesc ray, uint mask, float lets) {
  RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
  float farthest;
  const float share = TraceThroughHair(query, ray, mask, lets, 0.0, farthest);
  return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : share;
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
