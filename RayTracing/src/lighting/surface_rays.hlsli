// The rays our passes send from the view's surfaces over their hemisphere (the AO's, stage 3, ao.hlsl; the ambient
// light's, stage 5, gi.hlsl), in one place: a pixel's surface point from the scene depth, its shading normal (G-buffer
// A; view_point.hlsli's SeenNormal), its geometric normal from the depth of its neighbours (hair's: its shading
// normal), the rays' start lifted off the geometric surface by the bias, and their directions: cosine-weighted
// around the shading normal, never below the geometric surface, by the R2 sequence over ray index `frame * rays + i`,
// rotated per pixel (Cranley-Patterson), so frames and rays together cover the hemisphere evenly; in 0.32 fixed point,
// exact at any frame (a float's fraction of n * 0.7548... loses its low bits once n is in the tens of thousands).
// Include after scene_rays.hlsli; the includer declares, before including:
//   Texture2D<float> Depth;       // the scene depth's depth plane (reverse Z)
//   Texture2D<float4> GBufferA;   // world normal * 0.5 + 0.5
//   Texture2D<float4> GBufferB;   // alpha: the shading model in its low four bits (of 255)
// SPDX-License-Identifier: MIT

#include "lighting/game_surface.hlsli"  // FineDiffuse
#include "lighting/light_origin.hlsli"  // CloseLift
#include "indirect/ray_lift.h"

static const uint kHair = 7;  // Unreal's shading model of hair (G-buffer B)
static const float kPi = 3.14159265;

uint Hash(uint x) {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// PCG (O'Neill), as Jarzynski and Olano's hash: the tests' random numbers (tests/gi_reference.hlsl, probes.hlsl's
// Gather).
uint Pcg(inout uint state) {
  state = state * 747796405u + 2891336453u;
  const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
  return (word >> 22u) ^ word;
}
float Random(inout uint state) { return float(Pcg(state) >> 8) * (1.0 / 16777216.0); }

// A value of at least 0 as a half, rounded to one of the two halves round it at random, the nearer the likelier: right
// on average whichever way f32tof16 rounds.
uint RandomHalf(float v, inout uint state) {
  v = max(v, 0);
  uint h = f32tof16(v);
  if (f16tof32(h) > v && h > 0) --h;  // the half at or below v
  const float lo = f16tof32(h), hi = f16tof32(h + 1);
  return hi > lo && Random(state) < (v - lo) / (hi - lo) ? h + 1 : h;
}

// An orthonormal basis around n (Duff et al. 2017).
void Basis(float3 n, out float3 t, out float3 b) {
  const float s = n.z >= 0 ? 1.0 : -1.0;
  const float a = -1.0 / (s + n.z), c = n.x * n.y * a;
  t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
  b = float3(c, s + n.y * n.y * a, -n.y);
}

// The surface's geometric normal from the depth of its neighbours (each axis: the side nearer in depth, so a
// silhouette's background is not taken), toward the camera; the shading normal when the neighbours give none, or when
// an axis's nearer side is still a jump in depth (it runs along the shading normal by more than ~45 degrees: a leaflet
// a pixel or two wide has its background on both sides, and its normal from them lay sideways: the rays started beside
// the leaf and lit it from the wall behind; session 56, a palm's glowing leaves in the RR form).
float3 GeometricNormal(int2 pixel, float device_z, float3 surface, float3 shading, float3 to_camera) {
  const int2 limit = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy + ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy) - 1;
  float3 axis[2];
  [unroll] for (uint a = 0; a < 2; ++a) {
    const int2 step = a == 0 ? int2(1, 0) : int2(0, 1);
    const int2 p0 = clamp(pixel - step, int2(ViewRows[FF7RT_ROW_RECT_MIN].xy), limit);
    const int2 p1 = clamp(pixel + step, int2(ViewRows[FF7RT_ROW_RECT_MIN].xy), limit);
    const float z0 = Depth.Load(int3(p0, 0)), z1 = Depth.Load(int3(p1, 0));
    // (At the view's edge there is a neighbour on one side only: the pixel is none of its own.)
    const float d0 = p0[a] == pixel[a] ? 1e30 : abs(device_z - z0), d1 = p1[a] == pixel[a] ? 1e30 : abs(z1 - device_z);
    // Same-side depth jump on both neighbours (thin leaflet in front of a wall, or a wall pixel in a 1-px gap between
    // leaflets/rivets): on a continuous grazing plane z0 and z1 straddle device_z, while a 1-px silhouette jumps to the
    // same side on both neighbours even at grazing wall angles where dot(view, shading) < 0.7071 (session 62).
    if ((z0 - device_z) * (z1 - device_z) > 0 && min(d0, d1) > 0.02 * device_z) return shading;
    axis[a] = d1 < d0 ? SurfaceAt(p1, z1) - surface : surface - SurfaceAt(p0, z0);
    const float length_sq = dot(axis[a], axis[a]);
    if (length_sq > 0 && abs(dot(axis[a], shading)) > 0.7071 * sqrt(length_sq)) return shading;
  }
  const float3 n = cross(axis[0], axis[1]);
  if (!(dot(n, n) > 1e-12)) return shading;
  const float3 g = normalize(n);
  return dot(g, to_camera) < 0 ? -g : g;
}

// The lengths a ray lift's low seven bits stand for (ray_lift.h), and the least of them that is no shorter than `cm`.
float RayLiftCm(uint code) { return 0.1 * exp2((float(code & 127u) - 1.0) / FF7RT_RAY_LIFT_STEPS); }
uint RayLiftCode(float cm) {
  return uint(clamp(ceil(FF7RT_RAY_LIFT_STEPS * log2(max(cm, 0.1) * 10.0) + 1.0), 1.0, 127.0));
}

// The place over which a pixel's rays start: its surface, or over our own scene's where that stands before the drawn one
// (ray_lift.hlsl). `normal`: the surface's, or its shading normal, here taken on the camera's side as the lift was
// measured. A shader that has the scene fit's buffer, where the view's lifts and body marks are, says so before its
// include: #define FF7RT_PIXEL_MARKS Fit. The others (tests, a pass with other pixels than the scene's: NO_SCENE_PIXELS)
// start at the surface.
float3 OverOurs(int2 pixel, float3 surface, float3 normal) {
#if defined(FF7RT_PIXEL_MARKS) && !NO_SCENE_PIXELS
  const uint head = FF7RT_PIXEL_MARKS.Load(FF7RT_RAY_LIFTS_HEAD * 4);
  if ((head & 0xFFFF0000u) != FF7RT_RAY_LIFTS_TAG) return surface;
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 at = uint2(pixel - int2(ViewRows[FF7RT_ROW_RECT_MIN].xy));
  const uint word = FF7RT_RAY_LIFTS_AT(size.x, size.y) + at.y * (head & 0xFFFFu) + (at.x >> 2);
  const uint code = (FF7RT_PIXEL_MARKS.Load(word * 4) >> ((at.x & 3u) * 8)) & 0xFFu;
  if (code == 0) return surface;
  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  const float3 way = (code & FF7RT_RAY_LIFT_TOWARD_CAMERA) != 0 ? v : SeenNormal(normal, v);
  return surface + way * RayLiftCm(code);
#else
  return surface;
#endif
}

// A pixel's surface (its depth not the sky's) and what its rays start from.
struct SurfaceRays {
  float3 surface;    // the depth's point, translated world
  float3 over;       // the place its rays start over: the same point, or one over our copy of the surface (OverOurs)
  float3 origin;     // the rays' start: that place lifted along the geometric normal by `bias`
  float3 normal;     // the shading normal, on the camera's side (view_point.hlsli's SeenNormal)
  float3 geometric;  // the geometric normal, on the camera's side
  float3 tangent, bitangent;
  float distance;    // from the camera, cm
  float bias;        // cm: the start's lift, and a hit nearer than it is the surface itself
  uint2 rotation;    // the pixel's rotation of the sequence, 0.32 fixed point
  bool hair;         // Unreal's hair shading model
};

SurfaceRays SurfaceRaysAt(uint2 pixel, float device_z, float normal_bias, float normal_scale) {
  SurfaceRays s;
  s.surface = SurfaceAt(int2(pixel), device_z);
  const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface;
  s.distance = length(to_camera);
  const uint model = uint(round(GBufferB.Load(int3(pixel, 0)).a * 255)) & 15u;
  s.hair = model == kHair;
  // Hair's is the normal across its strand that faces the view, which the game samples its own ambient light about (it
  // finds the strand again from it and the view; G-buffer D holds which way is out of the head: docs/recon.md, "Hair
  // under our lights").
  const float3 normal =
      SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), to_camera / max(s.distance, 1e-3));
  s.normal = normal;
  // The rays spread around the shading normal (normal maps), but start off the geometric surface and never go below
  // it: a normal map tilts the hemisphere into the mesh (wicker, cobbles), whose own triangles would occlude it. The
  // depths of neighbouring strands lie on no surface: hair's normal serves for both.
  s.geometric = s.hair ? normal : GeometricNormal(int2(pixel), device_z, s.surface, normal, to_camera);
  s.over = OverOurs(int2(pixel), s.surface, s.geometric);
  // Our BLASes hold the finest LOD, the game draws coarser ones far off: the start is lifted along the geometric
  // normal by the bias, and a hit nearer than it again is the surface itself.
  s.bias = normal_bias + normal_scale * s.distance;
  s.origin = s.over + s.geometric * s.bias;
  Basis(normal, s.tangent, s.bitangent);
  const uint h = Hash(pixel.x * 0x9E3779B9u ^ Hash(pixel.y + 0x632BE5ABu));
  s.rotation = uint2(h << 16, h & 0xFFFF0000u) + 0x80000000u;  // 0.32 fixed point, with R2's 0.5
  return s;
}

// A character's rays start as near it as a lamp's do: our scene has its surface as the game draws it. From the
// environment's 2 to 4 cm out they began inside the chin and past the collar, and the neck there had a dark patch with a
// hard edge, like a bruise (docs/recon.md, "Bruises where skin meets skin").
SurfaceRays FromCloseBy(SurfaceRays s, float normal_bias, float normal_scale) {
  s.bias = CloseLift(normal_bias, normal_scale, s.distance);
  s.origin = s.over + s.geometric * s.bias;
  return s;
}

// The direction of the unit square's point `u`: cosine-weighted around the shading normal, mirrored above the
// geometric surface.
float3 RayDirectionOf(SurfaceRays s, float2 u) {
  const float phi = 2 * kPi * u.x, r = sqrt(u.y);
  const float3 local = float3(r * cos(phi), r * sin(phi), sqrt(max(0.0, 1 - u.y)));
  float3 direction = normalize(local.x * s.tangent + local.y * s.bitangent + local.z * s.normal);
  const float below = dot(direction, s.geometric);
  if (below < 0) direction -= 2 * below * s.geometric;  // mirrored above the geometric surface
  return direction;
}

// Ray `n` of the pixel's sequence: R2, frac(0.5 + n * (0.7548776662, 0.5698402910)) in 0.32 fixed point, wrapping as
// the fraction does, rotated a pixel.
float3 RayDirection(SurfaceRays s, uint n) {
  const uint2 q = s.rotation + n * uint2(0xC13FA9A9u, 0x91E10DA6u);
  return RayDirectionOf(s, float2(q >> 8) * (1.0 / 16777216.0));
}

// The RR form's ray `i` of the pixel at `frame` ("Every effect as NVIDIA intends", docs/plan.md, stage 6): white noise a
// pixel, frame and ray (lowbias32 chained), independent of the neighbours' and of the pixel's last frames' as NVIDIA's
// Ray Reconstruction guide asks, where the R2 sequence over frames is correlated by design.
float3 RayDirectionWhite(SurfaceRays s, uint2 pixel, uint frame, uint i) {
  const uint h = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ Hash(i + 0xA0E1u))));
  return RayDirectionOf(s, float2(h >> 8, Hash(h) >> 8) * (1.0 / 16777216.0));
}

// The rank-1 lattice's step for n directions (build 41): the step k with the largest least distance between the n
// points (i / n, k i / n mod 1) on the torus, k at most n / 2 (n - k is as good). 1 up to 4 and for 6 (build 40's
// order); 3 for 8, 5 for 12, 3 for 16.
static const uint kLatticeStep[61] = {1, 1, 1, 1, 1, 2, 1, 2, 3, 2, 3, 3, 5, 5, 3, 4, 3, 4, 5, 4, 3,
                                      8, 5, 5, 5, 7, 5, 5, 5, 12, 7, 12, 7, 7, 13, 6, 5, 6, 7, 7, 7,
                                      9, 5, 12, 7, 19, 7, 7, 7, 9, 7, 7, 7, 8, 7, 16, 9, 16, 17, 9, 7};

// Ray `i` of the pixel's `n` at `frame`, the RR form's characters (session 73, docs/plan.md, stage 6, "The faces'
// dots"): still white noise a pixel and frame (a pixel's rays independent of its neighbours' and of its last frames'),
// but its own n rays spread among themselves: each in its own azimuth sector of n (their start a random turn) and its
// own band of the cosine's radius, jittered within it. The bands go round a rank-1 lattice (build 41: ray i's band k i
// mod n from a random start, k from kLatticeStep, forward or back), so the n points spread over the square rather than
// along its diagonal (build 40's k = 1, the same up to 4 rays). Each ray alone is as RayDirectionWhite's (uniform over
// the square, so the mean is the same); the n together miss no side, which takes most of the noise out of their light
// where it changes smoothly with direction (a window on one side).
float3 RayDirectionStratified(SurfaceRays s, uint2 pixel, uint frame, uint i, uint n) {
  const uint set = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x51A7u)));
  const uint h = Hash(set ^ Hash(i + 0xA0E1u));
  const uint k = (kLatticeStep[min(n, 60u)] * i) % n;
  const uint turn = Hash(set + 0x3C6EF372u), band = (set % n + ((turn & 1u) != 0 ? k : n - k)) % n;
  const float2 jitter = float2(h >> 8, Hash(h) >> 8) * (1.0 / 16777216.0);
  const float2 u = float2(frac(float(turn >> 8) * (1.0 / 16777216.0) + (float(i) + jitter.x) / float(n)),
                          (float(band) + jitter.y) / float(n));
  return RayDirectionOf(s, u);
}

// Owen's scrambling of a 32 bit fraction (Laine and Karras's permutation between two bit reversals; Burley,
// "Practical Hash-based Owen Scrambling", 2020): each bit turned by a hash of the bits above it, so every aligned
// power-of-two block of values stays a block.
uint OwenScramble(uint x, uint seed) {
  x = reversebits(x);
  x += seed;
  x ^= x * 0x6C50B47Cu;
  x ^= x * 0xB82F1E52u;
  x ^= x * 0xC7AFE638u;
  x ^= x * 0x8D22F6E6u;
  return reversebits(x);
}

#include "lighting/sobol.hlsli"

// The Morton index of a pixel: its x and y (13 bits each) interleaved.
uint Morton(uint2 p) {
  uint2 q = p & 0x1FFFu;
  q = (q | (q << 8)) & 0x00FF00FFu;
  q = (q | (q << 4)) & 0x0F0F0F0Fu;
  q = (q | (q << 2)) & 0x33333333u;
  q = (q | (q << 1)) & 0x55555555u;
  return q.x | (q.y << 1);
}

// Ray `i` of the pixel's 2^log2_n at `frame` as one net over the screen (2026-12-09, the noise on skin; Ahmed and
// Wonka, "Screen-Space Blue-Noise Diffusion of Monte Carlo Sampling Error via Hierarchical Ordering of Pixels", 2020):
// the pixels take consecutive runs of one Owen-scrambled Sobol (0, 2) sequence in Morton order, so a pixel's own rays
// are a net among themselves (each quarter, half and band of the square once), and so are the rays of every aligned
// 2 x 2, 4 x 4, ... block of pixels together. Each pixel's rays are still uniform over the square and new every frame
// (the scramble's seeds and the blocks' corners change with the frame), but neighbours no longer draw alike by
// chance: what averages the picture over a few pixels (the game's subsurface pass on skin, before Ray Reconstruction
// sees it; Ray Reconstruction's own first frame after a camera cut) gets a far better mean than from each pixel's own
// white noise, which such a blur turns into blotches.
// NetPoint gives the net's point itself, in 0.32 fixed point, for what is no direction (a lamp's disc, the sun's): each
// `stream` a net of its own.
static const uint kNetAmbient = 0u, kNetAo = 1u, kNetContact = 2u, kNetSun = 0x10u;
static const uint kNetLamps = 0x11u;  // (kNetLamps + the lamp)
uint2 NetPoint(uint2 pixel, uint frame, uint stream, uint i, uint log2_n) {
  const uint f = Hash(frame * 0xCB1AB31Fu ^ (0x51A7u + stream * 0x9E37u));
  const uint order = (Morton(pixel + uint2(f & 0x1FFFu, f >> 19)) << log2_n) | i;
  const uint index = OwenScramble(order, Hash(f ^ 0x9E3779B9u));
  return uint2(OwenScramble(reversebits(index), Hash(f ^ 0x7F4A7C15u)),
               OwenScramble(SobolSecond(index), Hash(f ^ 0x94D049BBu)));
}

float2 UnitPoint(uint2 q) { return float2(q >> 8) * (1.0 / 16777216.0); }

// Squared radius and angle as fractions of the sun disc. Use a two-dimensional net for two or four rays.
// Giving the same stratum to both coordinates missed three quarters of the disc on newly seen scenery.
float2 SunDiscPoint(uint2 pixel, uint frame, uint i, uint rays) {
  if (rays > 1u) return UnitPoint(NetPoint(pixel, frame, kNetSun, i, firstbithigh(rays)));
  const uint h = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x5E7Du)));
  return UnitPoint(uint2(h, Hash(h)));
}

// Whether a pixel is lit as a body: skin, eyes or hair by the game's shading model (IsBody), or the strands it does not
// name: brows, lashes, stubble and fur, by the marks of the view (body_marks.hlsl; OverOurs says which shaders have
// them).
bool BodyPixel(int2 pixel, uint model) {
  if (IsBody(model)) return true;
#ifdef FF7RT_PIXEL_MARKS
  if (!MayBeStrands(model)) return false;
  const uint2 at = uint2(pixel - int2(ViewRows[FF7RT_ROW_RECT_MIN].xy));
  const uint row = FF7RT_BODY_MARKS_ROW(uint(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].x));
  return ((FF7RT_PIXEL_MARKS.Load((FF7RT_BODY_MARKS_AT + at.y * row + (at.x >> 5)) * 4) >> (at.x & 31u)) & 1u) != 0;
#else
  return false;
#endif
}

// Whether a pixel's surface is so bright that the grain of its bounced light is seen (body_marks.hlsl, Bright).
bool BrightPixel(int2 pixel) {
#if defined(FF7RT_PIXEL_MARKS) && !NO_SCENE_PIXELS
  if ((FF7RT_PIXEL_MARKS.Load(FF7RT_RAY_LIFTS_HEAD * 4) & 0xFFFF0000u) != FF7RT_RAY_LIFTS_TAG) return false;
  const uint2 size = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 at = uint2(pixel - int2(ViewRows[FF7RT_ROW_RECT_MIN].xy));
  const uint word = FF7RT_BRIGHT_MARKS_AT(size.x, size.y) + at.y * FF7RT_BODY_MARKS_ROW(size.x) + (at.x >> 5);
  return ((FF7RT_PIXEL_MARKS.Load(word * 4) >> (at.x & 31u)) & 1u) != 0;
#else
  return false;
#endif
}

// Whether such a pixel is of a coat of hair or fur. A brow is not: it lies on the skin and gets the light the skin does.
bool HairOrFur(uint model, bool body) { return body && !FineDiffuse(model) && model != kGameDefaultLit; }

float3 RayDirectionNet(SurfaceRays s, uint2 pixel, uint frame, uint i, uint log2_n) {
  return RayDirectionOf(s, UnitPoint(NetPoint(pixel, frame, kNetAmbient, i, log2_n)));
}

// A pixel's rays in the light passes (ao.hlsl, sun_shadow.hlsl, local_shadow.hlsl), by bits 8-12 of a word of their
// constants (screen_pass.cpp, BodyBits). What the game's subsurface pass blurs before Ray Reconstruction sees it
// (FineDiffuse) takes them from a net over the pixels, so that the blur finds their mean: of white noise it makes
// patches as wide as itself, which look like bruises on a face (docs/recon.md, "Bruises after a cut"). Bits 8-9: log2 of
// how many times the other pixels' rays it takes, for the first frames after a camera cut; bit 10: white noise as the
// others' (tests).
//
// Nothing blurs hair and other strands, a pixel or two wide: a lamp's wide disc with something before a tenth of it
// leaves every tenth of their pixels black, and Ray Reconstruction makes patches of those. They take two rays at least
// (BodyRaysLog2, bits 11-12), to opposite points: where a straight edge hides less than half of a disc, one of the two
// sees it, and no pixel is black. An eye's highlight is a few pixels of the lamp itself, which one ray in the lashes or
// the fringe switches on and off: eight, for there are few such pixels.
//
// Skin's shine is not blurred either, and at a light's soft edge one ray leaves it in shreds, which the motion blur
// draws out into lines: four.
struct PassRays {
  uint log2_n;  // 2^log2_n of them
  bool net;
  bool body;    // BodyPixel: hair in their way lets its share past
};

// log2 of the rays to a lamp, at least. `pairs`: 0 one for all, 1 more for eyes and strands, 2 for the skin too (the
// toggle hair_pairs; the light passes give skin its four by bits 8-9).
uint BodyRaysLog2(uint model, bool body, uint pairs) {
  if (!body || pairs == 0) return 0;
  if (model == kGameEye) return 3u;
  return FineDiffuse(model) ? (pairs > 1u ? 2u : 0u) : 1u;
}

PassRays PassRaysOf(int2 pixel, uint model, uint log2_rays, uint bits) {
  PassRays r;
  r.body = BodyPixel(pixel, model);
  r.net = FineDiffuse(model) && (bits & 0x400u) == 0;
  r.log2_n = log2_rays + (r.net ? (bits >> 8) & 3u : 0u);
  const uint least = BodyRaysLog2(model, r.body, (bits >> 11) & 3u);
  r.log2_n = max(r.log2_n, r.net ? least : min(least, 1u));  // (white noise has a second ray, the first's mirrored)
  return r;
}
