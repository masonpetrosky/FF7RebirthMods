// The RR form's guided rays (docs/plan.md, stage 6, "Rays guided by the last frame's rays"): a guide a 16 x 16 tile of
// the view rect, made from the last frame's rays of its pixels (each its world direction and the luminance of the light
// it brought back), on a 16 x 16 equal-area map of the sphere (Clarberg 2008, "Fast equal-area mapping of the
// (hemi)sphere using SIMD": the sphere's octants onto the square's triangles, each cell 4 pi / 256 sr; 8 x 8 cells
// were too coarse for the hall's openings: the noise's 90th percentile 0.93x the plain rays' against 0.81x; with the
// product below 0.87x against 0.76x).
// probes.hlsl's GuideBuild makes the guides; its PixelLight (PIXEL_GUIDED) weights each cell by its value x the pixel's
// own cosine density at the cell's centre (Lumen's product of the light and the BRDF; the tile's guide alone, its cells
// below many pixels' surfaces, helped little), draws its ray from that or the cosine lobe (one-sample MIS, the balance
// heuristic) and keeps it for the next frame's guide.
// The buffer (ScreenProbes, u9; src/probes.cpp, RecordPixelGuided): 16 bytes, then a pixel of the view rect 8 bytes
// (its ray's direction packed, the light's luminance as a float, below 0: none), then a tile kGuideCells floats (its
// cells' values, kept over frames).
// Include after probes_common.hlsli.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_PIXEL_GUIDE_HLSLI
#define FF7RT_PIXEL_GUIDE_HLSLI

static const uint kGuideTile = 16, kGuideSide = 16, kGuideCells = kGuideSide * kGuideSide;
// The pixels pick in two steps (the 256 cells' product walked twice a pixel cost 1.5 ms): one of 8 x 8 coarse cells
// (2 x 2 cells each, its value the sum of theirs, x the pixel's cosine density at its centre), then one of its four by
// its own product (all four alike where none has any).
static const uint kGuideCoarseSide = kGuideSide / 2, kGuideCoarse = kGuideCoarseSide * kGuideCoarseSide;
uint GuideFine(uint coarse, uint j) {  // the coarse cell's j-th cell (0-3)
  const uint2 c = uint2(coarse % kGuideCoarseSide, coarse / kGuideCoarseSide) * 2 + uint2(j & 1u, j >> 1);
  return c.y * kGuideSide + c.x;
}
uint GuideCoarseOf(uint cell) {
  const uint2 c = uint2(cell % kGuideSide, cell / kGuideSide) / 2;
  return c.y * kGuideCoarseSide + c.x;
}
static const float kGuideCosine = 0.3;  // the cosine lobe's share of the rays where a guide is
static const float kGuideKeep = 0.75;   // a cell's value: this share its last, the rest this frame's mean
static const uint kGuideRecordsAt = 16;

uint2 GuideRect() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
uint2 GuideGrid() { return (GuideRect() + kGuideTile - 1) / kGuideTile; }
uint GuideValuesAt() {
  const uint2 r = GuideRect();
  return kGuideRecordsAt + r.x * r.y * 8;
}
// rays_and_frame's bit 15: no guide this frame (its records are another view's or none).
bool GuideFresh() { return (rays_and_frame & 0x8000u) != 0; }

// A direction onto the square [-1, 1]^2, equal areas (Clarberg's forward map).
float2 GuideSquare(float3 w) {
  const float3 a = abs(w);
  const float r = sqrt(max(0.0, 1 - a.z));
  const float psi = (a.x > 0 || a.y > 0) ? atan2(a.y, a.x) * (2 / kPi) : 0;
  float v = psi * r, u = r - v;
  if (w.z < 0) {
    const float t = u;
    u = 1 - v;
    v = 1 - t;
  }
  return float2(w.x < 0 ? -u : u, w.y < 0 ? -v : v);
}

// The square's point back onto the sphere (Clarberg's inverse map).
float3 GuideDirection(float2 s) {
  const float2 a = abs(s);
  const float d = 1 - (a.x + a.y), r = 1 - abs(d);
  const float phi = (r > 0 ? (a.y - a.x) / r + 1 : 1) * (kPi / 4);
  const float z = (d >= 0 ? 1 : -1) * (1 - r * r);
  const float k = r * sqrt(max(0.0, 2 - r * r));
  return normalize(float3((s.x < 0 ? -1 : 1) * cos(phi) * k, (s.y < 0 ? -1 : 1) * sin(phi) * k, z));
}

uint GuideCell(float3 w) {
  const uint2 c = min(uint2((GuideSquare(w) * 0.5 + 0.5) * kGuideSide), kGuideSide - 1);
  return c.y * kGuideSide + c.x;
}

// The density of the pixel's cosine-weighted ray at the direction traced (surface_rays.hlsli, RayDirectionOf: cosine
// round the shading normal, a direction below the geometric surface mirrored above it): the lobe there plus the lobe
// at its mirror image, nothing below the geometric surface.
float CosineDensity(SurfaceRays s, float3 w) {
  const float wg = dot(w, s.geometric);
  if (!(wg > 0)) return 0;
  const float3 m = w - 2 * wg * s.geometric;
  return (max(0.0, dot(w, s.normal)) + max(0.0, dot(m, s.normal))) / kPi;
}

#endif  // FF7RT_PIXEL_GUIDE_HLSLI
