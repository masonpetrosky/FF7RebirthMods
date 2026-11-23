// Stage 5's screen probes (docs/plan.md, stage 5, "Screen probes, the build"): Lumen's Screen Probe Gather (Wright,
// SIGGRAPH 2022) with our cascades (probes.hlsl) as its world-space cache, on the probes' root signature
// (src/probes.cpp; ours the buffer at u9), in seven passes a frame (src/screen_probes.cpp):
//   Place (SCREEN_PLACE): a thread a kTile x kTile tile of the view rect: the uniform probe, at the tile's pixel the
//       frame picks (a Halton walk over its 256, the next three tried where it shows the sky; none: no probe), its
//       surface point and normals its record (probe index: the tile's).
//   Adapt (SCREEN_ADAPT, ADAPT_CELL 8 then 4): a thread a cell of the view rect: at its pixel the frame picks, where
//       the probes so far (the 4 uniform ones round it, at 4 the 8-cell's adaptive one too) take the point with no
//       weight (another surface: a room seen through a window, an edge), an adaptive probe there (Lumen's), its index
//       counted out from kMaxProbes (at most kMaxAdaptive) and noted in the level's cell map.
//   Trace (SCREEN_TRACE): a group a probe (the uniform, then the adaptive slots, those past the count idle), a thread
//       a ray: kRays rays, stratified over an equal-area map of the hemisphere round the probe's shading normal
//       (Shirley and Chiu's concentric disk lifted to the hemisphere), jittered by the frame and mirrored above the
//       geometric surface as the reference's; where lamps' lit patches lie in reach, half of them drawn toward those
//       (the lamps' rays, above Trace), each weighted by the balance heuristic; what each brings back (probes_common.hlsli,
//       GatherRay: the first SCREEN_HITS bounces traced, the cascades the rest) times its weight, with its direction.
//   Harmonics (SCREEN_HARMONICS): a group a probe: its rays' radiance projected to an L2 spherical harmonic (the
//       hemisphere it saw; nothing below it), the cosine lobe convolved in: irradiance over pi (Ramamoorthi and
//       Hanrahan 2001), 9 coefficients a colour.
//   Filter (SCREEN_FILTER): a thread a probe: its harmonic averaged with the uniform probes of the 3 x 3 tiles round
//       it (an adaptive probe's with the adaptive ones of the 3 x 3 cells round its own too), each weighted by how near
//       its point lies to the probe's plane (PlaneShare() of the distance from the camera + kPlaneFloor) and how alike
//       their normals (cos^8), taken only where a ray between the two gets through; its own weight 1.
//   Integrate (SCREEN_INTEGRATE): a thread a pixel: the 4 uniform probes round it (bilinear by tile centre) and the
//       adaptive ones of its 8 and 4 cells (by their nearness in pixels), each weighted by the pixel's distance from the
//       probe's plane and their normals (cos^4); the harmonics at the pixel's normal, at least 0. Where none takes the
//       pixel, the cascades' light (the pixels' sampling). B = PreExposure x it with our marker (the game form), or
//       added into Out (ACCUMULATE, the tests': .w + 1 a frame, + 65536 more where the cascades took it).
// All do nothing in a frame the probes do not work in (ProbesWork: our scene does not fit the view, or no sky yet).
// The buffer (ScreenProbes): every probe slot's record (kRecordBytes), its rays (float4 a ray: radiance, direction
// packed), its harmonic as traced, then as filtered; the adaptive count; the two cell maps. Laid out for kMaxProbes
// (4K's tiles) and as many adaptive slots, whatever the view.
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"
#if INTEGRATE_ALONG
#include "path_trace.hlsli"
#endif

static const uint kTile = 16;
static const uint kSide = 8;
static const uint kRays = kSide * kSide;
static const uint kMaxProbes = 240 * 135;  // 3840 x 2160 in tiles: src/screen_probes.cpp sizes the buffer alike
static const uint kMaxAdaptive = kMaxProbes;
static const uint kSlots = kMaxProbes + kMaxAdaptive;
static const uint kRecordBytes = 32;
static const uint kRaysAt = kSlots * kRecordBytes;
static const uint kHarmonicsBytes = 64;  // 27 halves (9 coefficients, rgb), scaled by kHarmonicScale
static const uint kHarmonicsAt = kRaysAt + kSlots * kRays * 16;
static const uint kFilteredAt = kHarmonicsAt + kSlots * kHarmonicsBytes;
static const uint kCountAt = kFilteredAt + kSlots * kHarmonicsBytes;  // the adaptive probes this frame (16 bytes)
static const uint kMap8At = kCountAt + 16;                              // a word an 8 x 8 cell: its adaptive probe
static const uint kMap4At = kMap8At + (3840 / 8) * (2160 / 8) * 4;      // a word a 4 x 4 cell
// Stage B's temporal filter: the last frame's view as Remember kept it (its TranslatedWorldToClip's rows, its
// PreViewTranslation, its camera, then parity, valid, the rect's size packed), then two histories of the pixels of the
// view rect, the one Integrate reads this frame and the one it writes (16 bytes a pixel: the light and its frames as
// halves, the distance from the camera in metres and the light's spread as halves, the normal packed; a distance
// below 0: none).
static const uint kPrevAt = kMap4At + (3840 / 4) * (2160 / 4) * 4;
static const uint kHistoryAt = kPrevAt + 128;
static const float kHistoryFrames = 16;  // the history's weight at most (15 of 16)
static const uint kNone = 0xFFFFFFFFu;
static const float kPlaneShare = 0.02, kPlaneFloor = 2;  // cm: a point's tolerance off a probe's plane

// The settings in samples_pitch (a light constant these passes have no other use for; src/screen_probes.cpp): its low
// 16 bits the plane tolerance's share of the distance in ten-thousandths (0: kPlaneShare), bit 16 the filter off,
// bit 17 no adaptive probes, bit 18 no temporal filter.
float PlaneShare() {
  const uint v = samples_pitch & 0xFFFFu;
  return v != 0 ? v / 10000.0 : kPlaneShare;
}
bool FilterOn() { return (samples_pitch & 0x10000u) == 0; }
bool AdaptOn() { return (samples_pitch & 0x20000u) == 0; }
bool TemporalOn() { return (samples_pitch & 0x40000u) == 0; }
// Tests only: bit 19 the placing the same every frame, bit 20 the rays the same every frame (where noise comes from).
uint PlacingFrame() { return (samples_pitch & 0x80000u) != 0 ? 0 : rays_and_frame >> 16; }
uint RaysFrame() { return (samples_pitch & 0x100000u) != 0 ? 0 : rays_and_frame >> 16; }
// Bit 21: 32 rays a probe instead of kRays (the cost's). Bit 22: no history taken this frame (the add-on's first frame
// after a frame without the screen probes: what the histories hold is older than the last view kept).
uint RaysUsed() { return (samples_pitch & 0x200000u) != 0 ? kRays / 2 : kRays; }
bool Fresh() { return (samples_pitch & 0x400000u) != 0; }
// Bits 23-24 (tests): the temporal filter's cap on a frame's outlier, in its spreads: 3 (0), 4 (1), 6 (2), none (3).
float OutlierCap() {
  const uint v = (samples_pitch >> 23) & 3u;
  return v == 0 ? 3.0 : v == 1 ? 4.0 : v == 2 ? 6.0 : 1e9;
}

uint2 RectSize() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
uint2 GridSize() { return (RectSize() + kTile - 1) / kTile; }
uint ProbeIndex(uint2 tile) { return tile.y * GridSize().x + tile.x; }
// At most twice the uniform probes adaptive ones (src/screen_probes.cpp dispatches that many slots).
uint AdaptiveLimit() {
  const uint2 grid = GridSize();
  return min(kMaxAdaptive, 2 * grid.x * grid.y);
}
uint AdaptiveCount() { return min(ScreenProbes.Load(kCountAt), AdaptiveLimit()); }

// A probe pass's i-th group or thread: the uniform probes first (by tile), then the adaptive slots; false past the
// adaptive count (an index past AdaptiveLimit() is never dispatched).
bool SlotProbe(uint i, out uint index) {
  const uint2 grid = GridSize();
  const uint tiles = grid.x * grid.y;
  index = i < tiles ? i : kMaxProbes + (i - tiles);
  return i < tiles || i - tiles < AdaptiveCount();
}

uint PackDirection(float3 d) {
  const uint2 q = uint2(saturate(OctFromDirection(d) * 0.5 + 0.5) * 65535 + 0.5);
  return q.x | (q.y << 16);
}
float3 UnpackDirection(uint v) { return DirectionFromOct(float2(v & 0xFFFFu, v >> 16) / 65535 * 2 - 1); }

struct ScreenProbe {
  uint2 offset;     // its pixel in the view rect
  float3 position;  // its surface point, translated world
  float3 normal;    // its shading normal
  float3 geometric;
};

bool LoadProbe(uint index, out ScreenProbe p) {
  const uint at = index * kRecordBytes;
  const uint pixel = ScreenProbes.Load(at);
  p.offset = uint2(pixel & 0xFFFFu, pixel >> 16);
  p.position = asfloat(ScreenProbes.Load3(at + 4));
  const uint2 n = ScreenProbes.Load2(at + 16);
  p.normal = UnpackDirection(n.x);
  p.geometric = UnpackDirection(n.y);
  return pixel != kNone;
}

void StoreProbe(uint index, uint2 offset, SurfaceRays s) {
  const uint at = index * kRecordBytes;
  ScreenProbes.Store(at, offset.x | (offset.y << 16));
  ScreenProbes.Store3(at + 4, asuint(s.surface));
  ScreenProbes.Store2(at + 16, uint2(PackDirection(s.normal), PackDirection(s.geometric)));
}

float Halton(uint i, uint base) {
  float f = 1, r = 0;
  while (i > 0) {
    f /= base;
    r += f * (i % base);
    i /= base;
  }
  return r;
}

// A pixel of a `cell` x `cell` square the frame picks (k: the k-th try).
uint2 PickedPixel(uint2 square, uint cell, uint k) {
  const uint i = (PlacingFrame() * 4 + k) % 256 + 1;
  return square * cell + min(uint2(Halton(i, 2) * cell, Halton(i, 3) * cell), cell - 1);
}

// A probe's harmonic as halves (stage B: Integrate read 144 bytes a probe as floats, up to six probes a pixel), scaled
// so that a sunlit surface's light stays well inside a half's range.
static const float kHarmonicScale = 1.0 / 64;

void StoreHarmonic(uint at, float3 c[9]) {
  float h[28];
  [unroll] for (uint k = 0; k < 9; ++k) {
    h[3 * k] = c[k].r * kHarmonicScale;
    h[3 * k + 1] = c[k].g * kHarmonicScale;
    h[3 * k + 2] = c[k].b * kHarmonicScale;
  }
  h[27] = 0;
  uint w[14];
  [unroll] for (uint i = 0; i < 14; ++i) w[i] = f32tof16(h[2 * i]) | (f32tof16(h[2 * i + 1]) << 16);
  ScreenProbes.Store4(at, uint4(w[0], w[1], w[2], w[3]));
  ScreenProbes.Store4(at + 16, uint4(w[4], w[5], w[6], w[7]));
  ScreenProbes.Store4(at + 32, uint4(w[8], w[9], w[10], w[11]));
  ScreenProbes.Store2(at + 48, uint2(w[12], w[13]));
}

void LoadHarmonic(uint at, out float3 c[9]) {
  const uint4 a = ScreenProbes.Load4(at), b = ScreenProbes.Load4(at + 16), d = ScreenProbes.Load4(at + 32);
  const uint2 e = ScreenProbes.Load2(at + 48);
  const uint w[14] = {a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w, d.x, d.y, d.z, d.w, e.x, e.y};
  float h[28];
  [unroll] for (uint i = 0; i < 14; ++i) {
    h[2 * i] = f16tof32(w[i]);
    h[2 * i + 1] = f16tof32(w[i] >> 16);
  }
  [unroll] for (uint k = 0; k < 9; ++k) c[k] = float3(h[3 * k], h[3 * k + 1], h[3 * k + 2]) / kHarmonicScale;
}

// The real L2 spherical harmonics at a unit direction.
void HarmonicBasis(float3 d, out float b[9]) {
  b[0] = 0.282095;
  b[1] = 0.488603 * d.y;
  b[2] = 0.488603 * d.z;
  b[3] = 0.488603 * d.x;
  b[4] = 1.092548 * d.x * d.y;
  b[5] = 1.092548 * d.y * d.z;
  b[6] = 0.315392 * (3 * d.z * d.z - 1);
  b[7] = 1.092548 * d.x * d.z;
  b[8] = 0.546274 * (d.x * d.x - d.y * d.y);
}

// A point's weight by its distance from a probe's plane: 1 on it, 0 past the tolerance.
float PlaneWeight(float3 probe_normal, float3 probe_position, float3 position, float tolerance) {
  return saturate(1 - abs(dot(probe_normal, position - probe_position)) / tolerance);
}

// A probe's weight at a surface point: its plane's and the normals' (cos^4).
float SurfaceWeight(ScreenProbe p, float3 position, float3 normal, float tolerance) {
  const float alike = saturate(dot(normal, p.normal)), alike2 = alike * alike;
  return alike2 * alike2 * PlaneWeight(p.normal, p.position, position, tolerance);
}

// The probes that take a pixel (`offset` in the view rect, its surface `s`): the 4 uniform ones round it, bilinear by
// tile centre, and up to two adaptive ones by their nearness (within their cell's size). Their indices and weights.
struct Taken {
  uint index[6];
  float weight[6];
  uint count;
  float weights;
};

void TakeProbe(inout Taken t, uint index, float w) {
  if (!(w > 1e-4)) return;
  t.index[t.count] = index;
  t.weight[t.count] = w;
  ++t.count;
  t.weights += w;
}

Taken ProbesAt(uint2 offset, SurfaceRays s, bool adaptive8, bool adaptive4) {
  Taken t;
  t.count = 0;
  t.weights = 0;
  const float tolerance = PlaneShare() * s.distance + kPlaneFloor;
  const float2 f = (float2(offset) + 0.5) / kTile - 0.5;
  const int2 base = int2(floor(f));
  const float2 a = f - float2(base);
  const int2 grid = int2(GridSize());
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(i & 1, i >> 1);
    const int2 q = base + corner;
    if (any(q < 0) || any(q >= grid)) continue;
    const uint index = ProbeIndex(uint2(q));
    ScreenProbe p;
    if (!LoadProbe(index, p)) continue;
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    TakeProbe(t, index, bilinear.x * bilinear.y * SurfaceWeight(p, s.surface, s.normal, tolerance));
  }
  const uint2 rect = RectSize();
  [unroll] for (uint level = 0; level < 2; ++level) {
    if (!(level == 0 ? adaptive8 : adaptive4)) continue;
    const uint cell = level == 0 ? 8 : 4;
    const uint cells_x = (rect.x + cell - 1) / cell;
    const uint index = ScreenProbes.Load((level == 0 ? kMap8At : kMap4At) + ((offset.y / cell) * cells_x + offset.x / cell) * 4);
    ScreenProbe p;
    if (index == kNone || !LoadProbe(index, p)) continue;
    const float near = saturate(1 - length(float2(p.offset) - float2(offset)) / cell);
    TakeProbe(t, index, near * SurfaceWeight(p, s.surface, s.normal, tolerance));
  }
  return t;
}

#if SCREEN_PLACE

[numthreads(8, 8, 1)] void Place(uint3 id : SV_DispatchThreadID) {
  const uint2 grid = GridSize();
  if (all(id.xy == 0)) ScreenProbes.Store(kCountAt, 0);  // the adaptive probes counted afresh (Adapt runs after)
  if (any(id.xy >= grid)) return;
  const uint at = ProbeIndex(id.xy) * kRecordBytes;
  if (!ProbesWork()) {
    ScreenProbes.Store(at, kNone);
    return;
  }
  const uint2 rect = RectSize();
  for (uint k = 0; k < 4; ++k) {
    const uint2 offset = PickedPixel(id.xy, kTile, k);
    if (any(offset >= rect)) continue;
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
    const float device_z = Depth.Load(int3(pixel, 0));
    if (!(device_z > 0)) continue;  // the sky
    StoreProbe(ProbeIndex(id.xy), offset, SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale));
    return;
  }
  ScreenProbes.Store(at, kNone);
}

#elif SCREEN_ADAPT

#ifndef ADAPT_CELL
#define ADAPT_CELL 8
#endif

[numthreads(8, 8, 1)] void Adapt(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize(), cells = (rect + ADAPT_CELL - 1) / ADAPT_CELL;
  if (any(id.xy >= cells)) return;
  const uint map_at = (ADAPT_CELL == 8 ? kMap8At : kMap4At) + (id.y * cells.x + id.x) * 4;
  ScreenProbes.Store(map_at, kNone);
  if (!ProbesWork() || !AdaptOn()) return;
  const uint2 offset = PickedPixel(id.xy, ADAPT_CELL, 0);
  if (any(offset >= rect)) return;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return;
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const Taken t = ProbesAt(offset, s, ADAPT_CELL == 4, false);
  if (t.weights > 1e-3) return;
  uint n;
  ScreenProbes.InterlockedAdd(kCountAt, 1, n);
  if (n >= AdaptiveLimit()) return;
  StoreProbe(kMaxProbes + n, offset, s);
  ScreenProbes.Store(map_at, kMaxProbes + n);
}

#elif SCREEN_TRACE

#ifndef SCREEN_HITS
#define SCREEN_HITS 1
#endif

// Shirley and Chiu's concentric map of the unit square onto the unit disk (area-preserving).
float2 ConcentricDisk(float2 u) {
  const float2 a = 2 * u - 1;
  if (a.x == 0 && a.y == 0) return 0;
  float r, phi;
  if (abs(a.x) > abs(a.y)) {
    r = a.x;
    phi = (kPi / 4) * (a.y / a.x);
  } else {
    r = a.y;
    phi = kPi / 2 - (kPi / 4) * (a.x / a.y);
  }
  return r * float2(cos(phi), sin(phi));
}

// The unit square onto the hemisphere round +z, equal areas to equal solid angles (the disk lifted: z = 1 - r^2).
float3 HemisphereEqualArea(float2 u) {
  const float2 d = ConcentricDisk(u);
  const float r2 = dot(d, d);
  return float3(d * sqrt(max(0.0, 2 - r2)), 1 - r2);
}

// The lamps' rays (stage B, after its first build: a probe's 64 rays met a lamp's lit patch by chance, and its light
// at night was mostly noise). A lamp lights the surfaces within its radius r of it, so from a probe d away its lit
// patch lies within the cone of half-angle asin(r / d) round the lamp: where some lamp's cone reaches above the probe's
// surface, half its rays are drawn in those cones (a lamp picked by its weight, its luminance over max(d, r)^2: its lit
// patch's share of the probe's light; then uniformly in its cone), the other half uniformly over the hemisphere
// (stratified 8 x 4), each ray weighted by the balance heuristic (Veach: 1 / (n_u p_u + n_g p_g) at its direction,
// both strategies' densities), so the sum stays the light's whatever the lamps' weights. A probe within a lamp's
// radius leaves that lamp to the uniform rays (its lit patch is all round). kMaxGuideLamps at most (lamps::kMaxGiven).
static const uint kMaxGuideLamps = 96;
groupshared float4 g_cone[kMaxGuideLamps];  // the cone's axis, the cosine of its half-angle
groupshared float g_cdf[kMaxGuideLamps];    // the lamps' weights summed up to each
groupshared float g_total;

[numthreads(64, 1, 1)] void Trace(uint3 group : SV_GroupID, uint t : SV_GroupIndex) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(group.x, index) || !LoadProbe(index, p)) return;  // Harmonics leaves it too (the whole group)
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const uint lamps = min(lamp_count, kMaxGuideLamps);
  for (uint j = t; j < lamps; j += 64) {
    const float4 a = asfloat(LampsIn.Load4(j * 64));  // position (world), inverse radius
    const float3 color = asfloat(LampsIn.Load3(j * 64 + 16));
    const float3 to = a.xyz + pre - p.position;
    const float d = length(to), r = 1 / max(a.w, 1e-6);
    const float sin_cone = r / max(d, 1e-3);
    float w = 0;
    float4 cone = float4(0, 0, 1, 1);
    if (sin_cone < 0.95) {  // outside its reach (within it the uniform rays find its light)
      cone = float4(to / d, sqrt(1 - sin_cone * sin_cone));
      if (dot(cone.xyz, p.normal) > -sin_cone)  // some of the cone above the surface
        w = (0.2126 * color.r + 0.7152 * color.g + 0.0722 * color.b) / (max(d, r) * max(d, r));
    }
    g_cone[j] = cone;
    g_cdf[j] = w;
  }
  GroupMemoryBarrierWithGroupSync();
  if (t == 0) {
    float sum = 0;
    for (uint j = 0; j < lamps; ++j) {
      sum += g_cdf[j];
      g_cdf[j] = sum;
    }
    g_total = sum;
  }
  GroupMemoryBarrierWithGroupSync();
  const float total = g_total;
  const uint used = RaysUsed();
  if (t >= used) {  // a ray this setting does not trace: nothing in the sum
    ScreenProbes.Store4(kRaysAt + (index * kRays + t) * 16, uint4(0, 0, 0, PackDirection(p.normal)));
    return;
  }
  const uint guided = total > 0 ? used / 2 : 0, uniform_rays = used - guided;
  const uint frame = RaysFrame();
  // Seeded by the probe's pixel, not its slot: the adaptive probes' slots follow the order Adapt's threads ran in, so
  // with the rays fixed (tests) they still changed from run to run.
  const uint pixel = p.offset.x | (p.offset.y << 16);
  uint state = Hash(pixel * 0x8DA6B343u ^ Hash(t * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x5C2Eu)));
  float3 tangent, bitangent;
  Basis(p.normal, tangent, bitangent);
  float3 direction;
  if (t < uniform_rays) {  // stratified over the equal-area square: 8 x 8, or 8 x 4 beside the lamps' rays
    const float rows = uniform_rays / kSide;
    const float2 u = float2((t % kSide + Random(state)) / kSide, (t / kSide + Random(state)) / rows);
    const float3 local = HemisphereEqualArea(u);
    direction = normalize(local.x * tangent + local.y * bitangent + local.z * p.normal);
  } else {  // a lamp by its weight (stratified over the sum), then uniformly in its cone
    const float pick = (t - uniform_rays + Random(state)) / guided * total;
    uint j = 0;
    while (j + 1 < lamps && g_cdf[j] <= pick) ++j;
    const float4 cone = g_cone[j];
    const float cos_a = 1 - Random(state) * (1 - cone.w), phi = 2 * kPi * Random(state);
    const float sin_a = sqrt(max(0.0, 1 - cos_a * cos_a));
    float3 ct, cb;
    Basis(cone.xyz, ct, cb);
    direction = normalize(sin_a * cos(phi) * ct + sin_a * sin(phi) * cb + cos_a * cone.xyz);
  }
  // The ray's weight: 1 / (n_u p_u + n_g p_g), over the hemisphere round the shading normal (none outside it).
  float3 radiance = 0;
  if (dot(direction, p.normal) > 0) {
    float guide = 0;
    for (uint j = 0; j < lamps && guided > 0; ++j) {
      const float4 cone = g_cone[j];
      const float share = (g_cdf[j] - (j > 0 ? g_cdf[j - 1] : 0)) / total;
      if (share > 0 && dot(direction, cone.xyz) >= cone.w) guide += share / (2 * kPi * (1 - cone.w));
    }
    const float weight = 1 / (uniform_rays / (2 * kPi) + guided * guide);
    float3 traced = direction;
    const float below = dot(traced, p.geometric);
    if (below < 0) traced -= 2 * below * p.geometric;  // mirrored above the geometric surface, as the reference's
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + p.offset;
    const SurfaceRays s = SurfaceRaysAt(pixel, Depth.Load(int3(pixel, 0)), normal_bias, normal_scale);
    radiance = weight * GatherRay(s.origin, s.bias, traced, SCREEN_HITS, asfloat(SkyLevelIn.Load3(0)), state);
    direction = traced;
  }
  // Its light already weighted: Harmonics sums them as they are.
  ScreenProbes.Store4(kRaysAt + (index * kRays + t) * 16, uint4(asuint(radiance), PackDirection(direction)));
}

#elif SCREEN_HARMONICS

groupshared float3 g_terms[kRays][9];
groupshared float3 g_coefficients[9];

[numthreads(64, 1, 1)] void Harmonics(uint3 group : SV_GroupID, uint t : SV_GroupIndex) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(group.x, index) || !LoadProbe(index, p)) return;  // the whole group alike
  const uint4 ray = ScreenProbes.Load4(kRaysAt + (index * kRays + t) * 16);
  float b[9];
  HarmonicBasis(UnpackDirection(ray.w), b);
  [unroll] for (uint k = 0; k < 9; ++k) g_terms[t][k] = asfloat(ray.xyz) * b[k];
  GroupMemoryBarrierWithGroupSync();
  if (t < 9) {
    float3 sum = 0;
    for (uint i = 0; i < kRays; ++i) sum += g_terms[i][t];
    // Each ray's light already over its density (Trace's weight; all uniform: 2 pi / kRays); the cosine lobe's A_l
    // over pi: 1, 2/3, 1/4 (l = 0, 1, 2).
    g_coefficients[t] = sum * (t == 0 ? 1.0 : (t < 4 ? 2.0 / 3.0 : 0.25));
  }
  GroupMemoryBarrierWithGroupSync();
  if (t != 0) return;
  float3 c[9];
  [unroll] for (uint k = 0; k < 9; ++k) c[k] = g_coefficients[k];
  StoreHarmonic(kHarmonicsAt + index * kHarmonicsBytes, c);
}

#elif SCREEN_FILTER

// A neighbour `n_index` of the probe `p` into its filtered harmonic: weighted by how alike their normals (cos^8) and
// how near its point lies to p's plane, and only where each sees the other (stage B, after the filter spread the
// market's lit rooms into the next ones behind the same facade: their back walls one plane, the wall between them in
// the way): a ray between the two points, each lifted off its surface as its rays start, through the environment.
void TakeNeighbour(ScreenProbe p, uint index, uint n_index, float tolerance, float lift, inout float3 sum[9],
                   inout float weights) {
  ScreenProbe n;
  if (n_index == index || !LoadProbe(n_index, n)) return;
  const float alike = saturate(dot(p.normal, n.normal)), alike2 = alike * alike, alike4 = alike2 * alike2;
  const float w = alike4 * alike4 * PlaneWeight(p.normal, p.position, n.position, tolerance);
  if (!(w > 0)) return;
  const float3 from = p.position + p.geometric * lift, to = n.position + n.geometric * lift;
  const float gap = length(to - from);
  if (gap > 1) {
    RayDesc ray;
    ray.Origin = from;
    ray.Direction = (to - from) / gap;
    ray.TMin = 0;
    ray.TMax = gap;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    TraceScene(query, ray, kStatic);
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return;
  }
  float3 c[9];
  LoadHarmonic(kHarmonicsAt + n_index * kHarmonicsBytes, c);
  [unroll] for (uint k = 0; k < 9; ++k) sum[k] += w * c[k];
  weights += w;
}

[numthreads(64, 1, 1)] void Filter(uint3 id : SV_DispatchThreadID) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(id.x, index) || !LoadProbe(index, p)) return;
  float3 sum[9];
  LoadHarmonic(kHarmonicsAt + index * kHarmonicsBytes, sum);
  float weights = 1;
  if (FilterOn()) {
    const uint2 grid = GridSize(), tile = index < kMaxProbes ? uint2(index % grid.x, index / grid.x) : p.offset / kTile;
    const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float distance = length(p.position - camera);
    const float tolerance = PlaneShare() * distance + kPlaneFloor, lift = normal_bias + normal_scale * distance;
    // The uniform probes of the 3 x 3 tiles round it.
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const int2 q = int2(tile) + int2(dx, dy);
        if (all(q >= 0) && all(q < int2(grid))) TakeNeighbour(p, index, ProbeIndex(uint2(q)), tolerance, lift, sum, weights);
      }
    // An adaptive probe (one the tiles' probes missed a surface for) with the adaptive probes of the 3 x 3 cells
    // round its own at both levels too (the far rooms at night: their light on a few such probes; stage B, after
    // the night's 90th percentile stayed noisy where none was filtered).
    if (index >= kMaxProbes && AdaptOn() && (samples_pitch & 0x2000000u) == 0) {  // bit 25 (tests): not these
      const uint2 rect = RectSize();
      [unroll] for (uint level = 0; level < 2; ++level) {
        const uint cell = level == 0 ? 8 : 4, at = level == 0 ? kMap8At : kMap4At;
        const int2 cells = int2((rect + cell - 1) / cell), mine = int2(p.offset / cell);
        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx) {
            const int2 q = mine + int2(dx, dy);
            if (any(q < 0) || any(q >= cells)) continue;
            const uint n_index = ScreenProbes.Load(at + (q.y * cells.x + q.x) * 4);
            if (n_index != kNone) TakeNeighbour(p, index, n_index, tolerance, lift, sum, weights);
          }
      }
    }
  }
  [unroll] for (uint k = 0; k < 9; ++k) sum[k] /= weights;
  StoreHarmonic(kFilteredAt + index * kHarmonicsBytes, sum);
}

#elif SCREEN_INTEGRATE


// The history this frame writes, at a pixel of the view rect.
uint HistoryWriteAt(uint2 offset) {
  const uint2 rect = RectSize();
  const uint parity = ScreenProbes.Load(kPrevAt + 96) & 1;  // the one written last frame, read now
  return kHistoryAt + (parity ^ 1) * rect.x * rect.y * 16 + (offset.y * rect.x + offset.x) * 16;
}

// The last frame's light at this pixel's surface (`world`: world cm, its normal `n`): its four history pixels round
// where the last view saw the point, bilinear, each taken only where its distance from the last camera and its normal
// agree; with its frames and the spread of its frames' light (the running mean of each frame's relative difference
// from the history before it, squared). False where none agrees.
bool History(float3 world, float3 n, out float3 light, out float frames, out float spread) {
  light = 0;
  frames = 0;
  spread = 0;
  const uint2 rect = RectSize();
  const uint4 info = ScreenProbes.Load4(kPrevAt + 96);
  if (!TemporalOn() || Fresh() || info.y == 0 || info.z != (rect.x | (rect.y << 16))) return false;
  const float3 p = world + asfloat(ScreenProbes.Load3(kPrevAt + 64));  // the last frame's translated world
  const float4 c = p.x * asfloat(ScreenProbes.Load4(kPrevAt)) + p.y * asfloat(ScreenProbes.Load4(kPrevAt + 16)) +
                   p.z * asfloat(ScreenProbes.Load4(kPrevAt + 32)) + asfloat(ScreenProbes.Load4(kPrevAt + 48));
  if (!(c.w > 0)) return false;
  const float2 ndc = c.xy / c.w;
  const float2 f = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * float2(rect) - 0.5;
  const int2 base = int2(floor(f));
  const float2 a = f - float2(base);
  const float expected = length(p - asfloat(ScreenProbes.Load3(kPrevAt + 80)));
  const uint read_at = kHistoryAt + (info.x & 1) * rect.x * rect.y * 16;
  float weights = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(i & 1, i >> 1);
    const int2 q = base + corner;
    if (any(q < 0) || any(q >= int2(rect))) continue;
    const uint4 h = ScreenProbes.Load4(read_at + (q.y * rect.x + q.x) * 16);
    const float distance = f16tof32(h.z) * 100;  // kept in metres
    if (!(distance > 0) || abs(distance - expected) > kPlaneShare * expected + kPlaneFloor) continue;
    if (dot(UnpackDirection(h.w), n) < 0.9) continue;
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    const float w = bilinear.x * bilinear.y;
    light += w * float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y));
    frames += w * f16tof32(h.y >> 16);
    spread += w * f16tof32(h.z >> 16);
    weights += w;
  }
  if (!(weights > 0.05)) return false;
  light /= weights;
  frames /= weights;
  spread /= weights;
  return true;
}

// Stage B, the history's length from each pixel's own noise (as the cascades' texels since probes build 7): long
// enough that what a frame's noise leaves is about kNoiseShare of the light (at most kLongestHistory frames, at least
// kHistoryFrames); a frame further than 4 times its own spread from the history (and 5%) a change of light: the
// history cut to 4 frames, so the light follows within a few frames. During a history's first 8 frames no change is
// called (its spread is still being learnt).
static const float kNoiseShare = 0.02, kLongestHistory = 256;

[numthreads(8, 8, 1)] void Integrate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !ProbesWork()) return;  // the game's light stays
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  const uint history_at = HistoryWriteAt(id.xy);
  if (!(device_z > 0)) {  // the sky
    ScreenProbes.Store4(history_at, uint4(0, 0, f32tof16(-1.0), 0));
    return;
  }
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) {  // SampleGI's not valid here: left as it is
    ScreenProbes.Store4(history_at, uint4(0, 0, f32tof16(-1.0), 0));
    return;
  }
#endif
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const Taken t = ProbesAt(id.xy, s, AdaptOn(), AdaptOn());
#if INTEGRATE_ALONG
  // Tests (stage 6, "Reflections at budget", A): the light toward the reflection lobe's dominant direction (the normal
  // and the mirror direction blended by the roughness, Unreal's GetSpecularDominantDir), not the normal's.
  const float4 gbuffer_b = GBufferB.Load(int3(pixel, 0));
  const float r = GameRoughness(gbuffer_b.b, uint(round(saturate(gbuffer_b.a) * 255)) & 15u), a = r * r;
  const float3 v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
  const float3 toward = normalize(lerp(s.normal, mirror, (1 - a) * (sqrt(1 - a) + a)));
#else
  const float3 toward = s.normal;
#endif
  float3 irradiance;
  const bool fallback = !(t.weights > 1e-3);
  if (!fallback) {
    float b[9];
    HarmonicBasis(toward, b);
    float3 sum = 0;
    for (uint i = 0; i < t.count; ++i) {
      float3 c[9];
      LoadHarmonic(kFilteredAt + t.index[i] * kHarmonicsBytes, c);
      float3 e = 0;
      [unroll] for (uint k = 0; k < 9; ++k) e += b[k] * c[k];
      sum += t.weight[i] * max(e, 0);
    }
    irradiance = sum / t.weights;
  } else {
    const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float3 toward_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
    if (!ProbesIrradiance(s.surface - pre, toward, toward_camera, s.geometric, irradiance)) {
      ScreenProbes.Store4(history_at, uint4(0, 0, f32tof16(-1.0), 0));
      return;
    }
  }
  // Stage B: over frames, the last frame's light at the same surface blended in, its share from the pixel's noise.
  float3 last;
  float frames = 0, spread = 0;
  if (History(s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, s.normal, last, frames, spread)) {
    const float mean = dot(last, float3(0.2126, 0.7152, 0.0722));
    const float d = (dot(irradiance, float3(0.2126, 0.7152, 0.0722)) - mean) / max(mean, 1e-4);
    const float sigma = max(sqrt(spread), 0.05);
    const bool learnt = frames >= 8;
    // An outlier halves the history (a lasting change halves it every frame, so the light follows within a few) and is
    // taken only up to 3 spreads off the history (a rare bright ray, a firefly, would pulse at a short history's
    // weight); its full difference still feeds the spread.
    if (learnt && abs(d) > 4 * sigma) frames = max(frames * 0.5, 4);
    frames = min(frames + 1, clamp(spread / (2 * kNoiseShare * kNoiseShare), kHistoryFrames, kLongestHistory));
    spread = lerp(spread, min(d * d, 100), max(1 / frames, 1.0 / 32));
    const float cap = OutlierCap() * sigma;
    const float taken = learnt ? clamp(d, -min(cap, 1.0), cap) : d;
    if (abs(d) > 1e-6) irradiance = last + (irradiance - last) * (taken / d);
    irradiance = lerp(last, irradiance, 1 / frames);
  } else {
    frames = 1;
    spread = 0;
  }
  irradiance = min(irradiance, kMaxIrradiance);
  // The light kept as halves rounded at random, up or down by how near each neighbour is (so a long history's small
  // steps are kept on average: rounded one way only, they were lost a part of a half's step a frame, and a history of
  // 256 frames settled several percent dark; the night's light over frames -5.9% against -2.3% at Kalm).
  uint state = Hash(id.x * 0x8DA6B343u ^ Hash(id.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x9E37u)));
  ScreenProbes.Store4(history_at, uint4(RandomHalf(irradiance.r, state) | (RandomHalf(irradiance.g, state) << 16),
                                        RandomHalf(irradiance.b, state) | (f32tof16(frames) << 16),
                                        f32tof16(s.distance / 100) | (f32tof16(spread) << 16),
                                        PackDirection(s.normal)));
#if ACCUMULATE
  const uint at = (id.y * out_pitch + id.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + float4(irradiance, fallback ? 65537 : 1)));
#else
  EnvironmentIrradianceB[pixel] = float4(irradiance * pre_exposure, 2);
#endif
}

#elif SCREEN_REMEMBER

// Stage B, after Integrate: this frame's view kept for the next frame's History, and the histories' parity turned
// (what Integrate wrote is read next); none kept in a frame the probes did not work in.
[numthreads(1, 1, 1)] void Remember() {
  const uint2 rect = RectSize();
  const uint parity = ScreenProbes.Load(kPrevAt + 96) & 1;
  [unroll] for (uint r = 0; r < 4; ++r)
    ScreenProbes.Store4(kPrevAt + r * 16, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + r]));
  ScreenProbes.Store3(kPrevAt + 64, asuint(ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz));
  ScreenProbes.Store3(kPrevAt + 80, asuint(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz));
  const bool worked = ProbesWork();
  ScreenProbes.Store4(kPrevAt + 96, uint4(worked ? parity ^ 1 : parity, worked ? 1 : 0, rect.x | (rect.y << 16), 0));
}

#endif
