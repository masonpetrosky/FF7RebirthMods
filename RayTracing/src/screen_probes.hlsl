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
//       a ray: kRays rays, one a texel of a kSide x kSide equal-area map of the hemisphere round the probe's shading
//       normal (Shirley and Chiu's concentric disk lifted to the hemisphere: each texel the same solid angle),
//       jittered in it by the frame and mirrored above the geometric surface as the reference's; what each brings back
//       (probes_common.hlsli, GatherRay: the first SCREEN_HITS bounces traced, the cascades the rest), with its
//       direction.
//   Harmonics (SCREEN_HARMONICS): a group a probe: its rays' radiance projected to an L2 spherical harmonic (the
//       hemisphere it saw; nothing below it), the cosine lobe convolved in: irradiance over pi (Ramamoorthi and
//       Hanrahan 2001), 9 coefficients a colour.
//   Filter (SCREEN_FILTER): a thread a probe: a uniform probe's harmonic averaged with its 3 x 3 uniform neighbours',
//       each weighted by how near its point lies to the probe's plane (PlaneShare() of the distance from the camera
//       + kPlaneFloor) and how alike their normals (cos^8), its own weight 1; an adaptive probe's kept as it is.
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

static const uint kTile = 16;
static const uint kSide = 8;
static const uint kRays = kSide * kSide;
static const uint kMaxProbes = 240 * 135;  // 3840 x 2160 in tiles: src/screen_probes.cpp sizes the buffer alike
static const uint kMaxAdaptive = kMaxProbes;
static const uint kSlots = kMaxProbes + kMaxAdaptive;
static const uint kRecordBytes = 32;
static const uint kRaysAt = kSlots * kRecordBytes;
static const uint kHarmonicsBytes = 9 * 16;
static const uint kHarmonicsAt = kRaysAt + kSlots * kRays * 16;
static const uint kFilteredAt = kHarmonicsAt + kSlots * kHarmonicsBytes;
static const uint kCountAt = kFilteredAt + kSlots * kHarmonicsBytes;  // the adaptive probes this frame (16 bytes)
static const uint kMap8At = kCountAt + 16;                              // a word an 8 x 8 cell: its adaptive probe
static const uint kMap4At = kMap8At + (3840 / 8) * (2160 / 8) * 4;      // a word a 4 x 4 cell
// Stage B's temporal filter: the last frame's view as Remember kept it (its TranslatedWorldToClip's rows, its
// PreViewTranslation, its camera, then parity, valid, the rect's size packed), then two histories of the pixels of the
// view rect, the one Integrate reads this frame and the one it writes (16 bytes a pixel: the light and its frames as
// halves, the distance from the camera, the normal packed; a distance below 0: none).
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
  const uint i = ((rays_and_frame >> 16) * 4 + k) % 256 + 1;
  return square * cell + min(uint2(Halton(i, 2) * cell, Halton(i, 3) * cell), cell - 1);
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

[numthreads(64, 1, 1)] void Trace(uint3 group : SV_GroupID, uint t : SV_GroupIndex) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(group.x, index) || !LoadProbe(index, p)) return;  // Harmonics leaves it too
  const uint frame = rays_and_frame >> 16;
  uint state = Hash(index * 0x8DA6B343u ^ Hash(t * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x5C2Eu)));
  const float2 u = (float2(t % kSide, t / kSide) + float2(Random(state), Random(state))) / kSide;
  const float3 local = HemisphereEqualArea(u);
  float3 tangent, bitangent;
  Basis(p.normal, tangent, bitangent);
  float3 direction = normalize(local.x * tangent + local.y * bitangent + local.z * p.normal);
  const float below = dot(direction, p.geometric);
  if (below < 0) direction -= 2 * below * p.geometric;  // mirrored above the geometric surface, as the reference's
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + p.offset;
  const SurfaceRays s = SurfaceRaysAt(pixel, Depth.Load(int3(pixel, 0)), normal_bias, normal_scale);
  const float3 radiance = GatherRay(s.origin, s.bias, direction, SCREEN_HITS, asfloat(SkyLevelIn.Load3(0)), state);
  ScreenProbes.Store4(kRaysAt + (index * kRays + t) * 16, uint4(asuint(radiance), PackDirection(direction)));
}

#elif SCREEN_HARMONICS

groupshared float3 g_terms[kRays][9];

[numthreads(64, 1, 1)] void Harmonics(uint3 group : SV_GroupID, uint t : SV_GroupIndex) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(group.x, index) || !LoadProbe(index, p)) return;  // the whole group alike
  const uint4 ray = ScreenProbes.Load4(kRaysAt + (index * kRays + t) * 16);
  float b[9];
  HarmonicBasis(UnpackDirection(ray.w), b);
  [unroll] for (uint k = 0; k < 9; ++k) g_terms[t][k] = asfloat(ray.xyz) * b[k];
  GroupMemoryBarrierWithGroupSync();
  if (t >= 9) return;
  float3 sum = 0;
  for (uint i = 0; i < kRays; ++i) sum += g_terms[i][t];
  // Each ray the same solid angle 2 pi / kRays; the cosine lobe's A_l over pi: 1, 2/3, 1/4 (l = 0, 1, 2).
  const float lobe = t == 0 ? 1.0 : (t < 4 ? 2.0 / 3.0 : 0.25);
  ScreenProbes.Store4(kHarmonicsAt + index * kHarmonicsBytes + t * 16,
                      asuint(float4(sum * (2 * kPi / kRays) * lobe, 0)));
}

#elif SCREEN_FILTER

[numthreads(64, 1, 1)] void Filter(uint3 id : SV_DispatchThreadID) {
  uint index;
  ScreenProbe p;
  if (!SlotProbe(id.x, index) || !LoadProbe(index, p)) return;
  float3 sum[9];
  [unroll] for (uint k = 0; k < 9; ++k)
    sum[k] = asfloat(ScreenProbes.Load3(kHarmonicsAt + index * kHarmonicsBytes + k * 16));
  float weights = 1;
  if (index < kMaxProbes && FilterOn()) {  // a uniform probe: with its 3 x 3 uniform neighbours
    const uint2 grid = GridSize(), tile = uint2(index % grid.x, index / grid.x);
    const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float tolerance = PlaneShare() * length(p.position - camera) + kPlaneFloor;
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const int2 q = int2(tile) + int2(dx, dy);
        if ((dx == 0 && dy == 0) || any(q < 0) || any(q >= int2(grid))) continue;
        const uint n_index = ProbeIndex(uint2(q));
        ScreenProbe n;
        if (!LoadProbe(n_index, n)) continue;
        const float alike = saturate(dot(p.normal, n.normal)), alike2 = alike * alike, alike4 = alike2 * alike2;
        const float w = alike4 * alike4 * PlaneWeight(p.normal, p.position, n.position, tolerance);
        if (!(w > 0)) continue;
        [unroll] for (uint k = 0; k < 9; ++k)
          sum[k] += w * asfloat(ScreenProbes.Load3(kHarmonicsAt + n_index * kHarmonicsBytes + k * 16));
        weights += w;
      }
  }
  [unroll] for (uint k = 0; k < 9; ++k)
    ScreenProbes.Store4(kFilteredAt + index * kHarmonicsBytes + k * 16, asuint(float4(sum[k] / weights, 0)));
}

#elif SCREEN_INTEGRATE

// The history this frame writes, at a pixel of the view rect.
uint HistoryWriteAt(uint2 offset) {
  const uint2 rect = RectSize();
  const uint parity = ScreenProbes.Load(kPrevAt + 96) & 1;  // the one written last frame, read now
  return kHistoryAt + (parity ^ 1) * rect.x * rect.y * 16 + (offset.y * rect.x + offset.x) * 16;
}

// The last frame's light at this pixel's surface (`world`: world cm, its normal `n`, its distance `distance` from
// this frame's camera): its four history pixels round where the last view saw the point, bilinear, each taken only
// where its distance from the last camera and its normal agree. False where none does.
bool History(float3 world, float3 n, out float3 light, out float frames) {
  light = 0;
  frames = 0;
  const uint2 rect = RectSize();
  const uint4 info = ScreenProbes.Load4(kPrevAt + 96);
  if (!TemporalOn() || info.y == 0 || info.z != (rect.x | (rect.y << 16))) return false;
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
    const float distance = asfloat(h.z);
    if (!(distance > 0) || abs(distance - expected) > kPlaneShare * expected + kPlaneFloor) continue;
    if (dot(UnpackDirection(h.w), n) < 0.9) continue;
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    const float w = bilinear.x * bilinear.y;
    light += w * float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y));
    frames += w * f16tof32(h.y >> 16);
    weights += w;
  }
  if (!(weights > 0.05)) return false;
  light /= weights;
  frames /= weights;
  return true;
}

[numthreads(8, 8, 1)] void Integrate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !ProbesWork()) return;  // the game's light stays
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const float device_z = Depth.Load(int3(pixel, 0));
  const uint history_at = HistoryWriteAt(id.xy);
  if (!(device_z > 0)) {  // the sky
    ScreenProbes.Store4(history_at, uint4(0, 0, asuint(-1.0), 0));
    return;
  }
#if !ACCUMULATE
  if (EnvironmentIrradianceB[pixel].a == 0) {  // SampleGI's not valid here: left as it is
    ScreenProbes.Store4(history_at, uint4(0, 0, asuint(-1.0), 0));
    return;
  }
#endif
  const SurfaceRays s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const Taken t = ProbesAt(id.xy, s, AdaptOn(), AdaptOn());
  float3 irradiance;
  const bool fallback = !(t.weights > 1e-3);
  if (!fallback) {
    float b[9];
    HarmonicBasis(s.normal, b);
    float3 sum = 0;
    for (uint i = 0; i < t.count; ++i) {
      float3 e = 0;
      [unroll] for (uint k = 0; k < 9; ++k)
        e += b[k] * asfloat(ScreenProbes.Load3(kFilteredAt + t.index[i] * kHarmonicsBytes + k * 16));
      sum += t.weight[i] * max(e, 0);
    }
    irradiance = sum / t.weights;
  } else {
    const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    const float3 toward_camera = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
    if (!ProbesIrradiance(s.surface - pre, s.normal, toward_camera, s.geometric, irradiance)) {
      ScreenProbes.Store4(history_at, uint4(0, 0, asuint(-1.0), 0));
      return;
    }
  }
  // Stage B: over frames, the last frame's light at the same surface blended in (its frames' share, at most 15 of 16).
  float3 last;
  float frames = 0;
  if (History(s.surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, s.normal, last, frames)) {
    frames = min(frames + 1, kHistoryFrames);
    irradiance = lerp(last, irradiance, 1 / frames);
  } else {
    frames = 1;
  }
  irradiance = min(irradiance, kMaxIrradiance);
  ScreenProbes.Store4(history_at, uint4(f32tof16(irradiance.r) | (f32tof16(irradiance.g) << 16),
                                        f32tof16(irradiance.b) | (f32tof16(frames) << 16), asuint(s.distance),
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
