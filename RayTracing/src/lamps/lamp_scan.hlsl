// What glows in the game's picture, found so that it can light the place as a lamp (lamp_scan.hpp). The base pass has
// drawn the things' own glow and nothing else yet: no lamp, no sun, no bake. So every bright pixel in it is a piece of
// a lamp's glass, a sign or a screen, whatever the game draws it by.
//   Clear (64):    the buffer empty, the frame noted.
//   Find (8, 8):   each bright pixel's light added to its cell of the world (lamp_scan.h).
//   Look (64):     how much of each place that the CPU asks for the camera sees, so that a lamp that is not lit any more
//                  is told from one that somebody stands before.
//   Name (1):      which of the scene's instances the glass of the lamp asked about is of.
//   Copies (64):   that one's others, whatever way the camera looks, where it is one of the environment's: a street has
//                  the same lamp a dozen times, and the one right over the camera is never in the picture.
//   Match (64):    where it is a prop, which one of the game's own table of them: our scene has a prop only while the
//                  game draws it, and that table has them all (scene_places.h).
//   PropCopies (64)   that one's others in the table.
// Bindings: t0 the scene's depth; the picture as our copy's rows t1 (ray tracing) or the game's own target u4 (PICTURE_UAV,
// path tracing); t2 the places to look at (float4: world, cm, and how large) and the lamp asked about; t3 the scene; t4
// its instances, the environment's first; t5 the game's props; b1 the View; u0 the buffer; u3 scene_fit.hlsl's verdict.
// SPDX-License-Identifier: MIT

#include "lamps/lamp_scan.h"
#include "geometry/scene_places.h"
#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);
ByteAddressBuffer PictureRows : register(t1);
ByteAddressBuffer Looks : register(t2);
RaytracingAccelerationStructure Scene : register(t3);
ByteAddressBuffer Instances : register(t4);  // D3D12_RAYTRACING_INSTANCE_DESC, 64 bytes (group_instances.hlsl)
ByteAddressBuffer Places : register(t5);     // scene_places.h; read in Match and PropCopies alone
RWByteAddressBuffer Work : register(u0);
RWByteAddressBuffer Fit : register(u3);
#if PICTURE_UAV
RWTexture2D<float4> PictureUav : register(u4);
#endif

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];
};
cbuffer Constants : register(b0, space99) {
  uint frame;
  uint look_count;
  uint rows_pitch, rows_size;  // the copy's bytes a row; its width and height << 16
  float inv_pre_exposure;
  float least, most;  // nits: what is darker than the one is no lamp, what is brighter than the other counts as that
  float farthest;     // cm
  uint instances;     // how many of the environment's there are: the ones from there on are characters and props
};

#include "gpu/view_point.hlsli"

static const uint kStatic = 0x02u, kDynamic = 0x04u, kBodies = 0x08u;  // draws.hpp: the environment; props; people
static const float kThick = 10;                      // cm

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

[numthreads(64, 1, 1)] void Clear(uint3 id : SV_DispatchThreadID) {
  const uint at = id.x * 16;
  if (at < FF7RT_SCAN_BYTES) Work.Store4(at, id.x == 0 ? uint4(0, frame, look_count, 0) : 0);
}

// The picture there, in nits; 0 where it holds no number.
float3 Picture(uint2 pixel) {
#if PICTURE_UAV
  uint w, h;
  PictureUav.GetDimensions(w, h);
  if (pixel.x >= w || pixel.y >= h) return 0;
  const float3 c = PictureUav[pixel].rgb;
#else
  if (pixel.x >= (rows_size & 0xFFFFu) || pixel.y >= (rows_size >> 16)) return 0;
  const uint2 raw = PictureRows.Load2(pixel.y * rows_pitch + pixel.x * 8);
  const float3 c = float3(f16tof32(raw.x), f16tof32(raw.x >> 16), f16tof32(raw.y));
#endif
  const float3 nits = all(isfinite(c)) ? max(c, 0) * inv_pre_exposure : 0;
  const float peak = max(nits.r, max(nits.g, nits.b));
  return peak > most ? nits * (most / peak) : nits;
}

// The way from a pixel to the one `step` pixels on, on the side that lies on the same thing (the nearer in depth).
float3 Along(int2 pixel, int2 step, float3 surface, float device_z) {
  const float on = Depth.Load(int3(pixel + step, 0)), back = Depth.Load(int3(pixel - step, 0));
  return abs(on - device_z) <= abs(back - device_z) ? SurfaceAt(pixel + step, on) - surface
                                                    : surface - SurfaceAt(pixel - step, back);
}

struct Piece {
  uint cell;     // its cell's number; 0: nothing glows here
  uint4 light;   // r g b and the area
  uint3 place;
  int3 facing;
};

Piece PieceAt(uint2 id) {
  Piece p = (Piece)0;
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  const uint2 within = id * FF7RT_SCAN_STEP + uint2(frame % FF7RT_SCAN_STEP, (frame / FF7RT_SCAN_STEP) % FF7RT_SCAN_STEP);
  if (any(within >= rect)) return p;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + within;
  const float3 nits = Picture(pixel);
  if (!(Luminance(nits) > least)) return p;
  const float device_z = Depth.Load(int3(pixel, 0));
  if (!(device_z > 0)) return p;  // (the sky)
  const float3 surface = SurfaceAt(int2(pixel), device_z);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float d = length(surface - camera);
  if (!(d > 1 && d < farthest)) return p;
  const float3 way = (surface - camera) / d;
  // What glows on somebody goes where they go.
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = way;
  ray.TMin = max(d - kThick, 0);
  ray.TMax = d + kThick;
  RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> body;
  body.TraceRayInline(Scene, RAY_FLAG_NONE, kBodies, ray);
  body.Proceed();
  if (body.CommittedStatus() == COMMITTED_TRIANGLE_HIT) return p;
  // The pixels' frustum cut square to the way there, m^2.
  const float3 right = SurfaceAt(int2(pixel) + int2(1, 0), device_z) - surface;
  const float3 down = SurfaceAt(int2(pixel) + int2(0, 1), device_z) - surface;
  const float area = abs(dot(cross(right, down), way)) * (FF7RT_SCAN_STEP * FF7RT_SCAN_STEP * 1e-4);
  const float cd = Luminance(nits) * area;
  float3 normal = cross(Along(int2(pixel), int2(1, 0), surface, device_z), Along(int2(pixel), int2(0, 1), surface, device_z));
  normal = dot(normal, normal) > 0 ? normalize(normal) : -way;
  if (dot(normal, way) > 0) normal = -normal;
  const float3 at = (surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz) / FF7RT_SCAN_CELL;
  const uint3 cell = uint3(int3(floor(at))) & 1023u;
  p.cell = 1u << 30 | cell.x | cell.y << 10 | cell.z << 20;
  p.light = uint4(uint3(nits * area * FF7RT_SCAN_UNIT_CD + 0.5), uint(area * FF7RT_SCAN_UNIT_AREA + 0.5));
  p.place = uint3(frac(at) * cd * FF7RT_SCAN_UNIT_CD + 0.5);
  p.facing = int3(round(normal * cd * FF7RT_SCAN_UNIT_CD));
  return p;
}

uint Hash(uint x) {
  x ^= x >> 16;
  x *= 0x7FEB352Du;
  x ^= x >> 15;
  x *= 0x846CA68Bu;
  return x ^ (x >> 16);
}

// (What finds no room within 16 places of its own is left out: the table is far larger than any place has lamps.)
void AddTo(uint cell, uint pixels, uint4 light, uint3 place, int3 facing) {
  if (Work.Load(0) > FF7RT_SCAN_MOST_CELLS) return;
  uint slot = Hash(cell) % FF7RT_SCAN_CELLS;
  [loop] for (uint i = 0; i < 16; ++i) {
    const uint at = FF7RT_SCAN_TABLE_AT + slot * FF7RT_SCAN_CELL_BYTES;
    uint was;
    Work.InterlockedCompareExchange(at, 0, cell, was);
    if (was == 0) {
      uint n;
      Work.InterlockedAdd(0, 1, n);
      Work.Store(FF7RT_SCAN_LIST_AT + n * 4, slot);
    }
    if (was == 0 || was == cell) {
      Work.InterlockedAdd(at + 4, pixels);
      [unroll] for (uint k = 0; k < 4; ++k) Work.InterlockedAdd(at + 8 + k * 4, light[k]);
      [unroll] for (uint c = 0; c < 3; ++c) {
        Work.InterlockedAdd(at + 24 + c * 4, place[c]);
        Work.InterlockedAdd(at + 36 + c * 4, asuint(facing[c]));
      }
      return;
    }
    slot = (slot + 1) % FF7RT_SCAN_CELLS;
  }
}

[numthreads(8, 8, 1)] void Find(uint3 id : SV_DispatchThreadID) {
  Piece p = (Piece)0;
  if (Fit.Load(0) == 0 && Work.Load(0) <= FF7RT_SCAN_MOST_CELLS) p = PieceAt(id.xy);
  // The pixels side by side are mostly of one cell: added up first, one goes to the table for all of them.
  [loop] while (WaveActiveAnyTrue(p.cell != 0)) {
    const uint cell = WaveActiveMax(p.cell);
    const bool its = p.cell == cell;
    const uint pixels = WaveActiveCountBits(its);
    const uint4 light = WaveActiveSum(its ? p.light : 0);
    const uint3 place = WaveActiveSum(its ? p.place : 0);
    const int3 facing = WaveActiveSum(its ? p.facing : 0);
    if (WaveIsFirstLane()) AddTo(cell, pixels, light, place, facing);
    if (its) p.cell = 0;
  }
}

// The pixel at one of `of` points of the disc round `at` (translated world) that faces the camera; false: the picture
// does not hold it.
bool PixelOf(float3 at, float radius, float3 camera, uint i, uint of, out int2 pixel) {
  const float3 way = normalize(at - camera);
  const float3 across = normalize(cross(way, abs(way.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0)));
  const float r = radius * sqrt((i + 0.5) / of), turn = 2.399963 * i + 0.7 * (frame & 63u);
  const float3 p = at + r * (cos(turn) * across + sin(turn) * cross(across, way));
  const float4 clip = p.x * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP] +
                      p.y * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1] +
                      p.z * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2] +
                      ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 3];
  pixel = 0;
  if (!(clip.w > 1)) return false;
  const float2 uv = float2(0.5 + 0.5 * clip.x / clip.w, 0.5 - 0.5 * clip.y / clip.w);
  if (any(uv <= 0) || any(uv >= 1)) return false;
  pixel = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy + uv * ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  return true;
}

[numthreads(64, 1, 1)] void Look(uint3 id : SV_DispatchThreadID) {
  if (id.x >= look_count || Fit.Load(0) != 0) return;
  const float4 ball = asfloat(Looks.Load4(id.x * 16));
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 at = ball.xyz + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float d = length(at - camera);
  if (!(d > 1)) return;
  uint seen = 0;
  for (uint i = 0; i < FF7RT_SCAN_POINTS; ++i) {
    int2 pixel;
    if (!PixelOf(at, ball.w, camera, i, FF7RT_SCAN_POINTS, pixel)) continue;
    const float device_z = Depth.Load(int3(pixel, 0));
    if (!(device_z > 0) || length(SurfaceAt(pixel, device_z) - camera) > d - ball.w - 3 * kThick) ++seen;
  }
  Work.Store(FF7RT_SCAN_SEEN_AT + id.x * 4, seen);
}

[numthreads(1, 1, 1)] void Name() {
  if (Fit.Load(0) != 0) return;
  const float4 ball = asfloat(Looks.Load4(FF7RT_SCAN_ASK_AT));
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 at = ball.xyz + ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  if (!(length(at - camera) > 1)) return;
  // What most of its bright pixels lie on. Where our scene lacks the lamp itself a wall or a pipe stands close behind it
  // (in the Mythril Mine 9 cm behind a lantern, whose copies then were bricks), so nothing else will do.
  static const uint kTries = 64, kNames = 8;
  uint names[kNames], votes[kNames], count = 0, bright = 0;
  uint n;
  [unroll] for (n = 0; n < kNames; ++n) names[n] = votes[n] = 0;
  [loop] for (uint i = 0; i < kTries; ++i) {
    int2 pixel;
    if (!PixelOf(at, ball.w, camera, i, kTries, pixel) || !(Luminance(Picture(uint2(pixel))) > least)) continue;
    const float device_z = Depth.Load(int3(pixel, 0));
    if (!(device_z > 0)) continue;
    const float3 surface = SurfaceAt(pixel, device_z);
    if (distance(surface, at) > ball.w + 3 * kThick) continue;
    ++bright;
    const float d = length(surface - camera), slack = 1.5 + 0.0005 * d;
    RayDesc ray;
    ray.Origin = camera;
    ray.Direction = (surface - camera) / d;
    ray.TMin = max(d - slack, 0);
    ray.TMax = d + slack;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> glass;
    glass.TraceRayInline(Scene, RAY_FLAG_NONE, kStatic | kDynamic, ray);
    glass.Proceed();
    if (glass.CommittedStatus() != COMMITTED_TRIANGLE_HIT) continue;
    const uint name = glass.CommittedInstanceIndex() + 1;
    for (n = 0; n < count && names[n] != name; ++n) {}
    if (n == kNames) continue;
    names[n] = name;
    ++votes[n];
    count = max(count, n + 1);
  }
  uint best = 0;
  [unroll] for (n = 1; n < kNames; ++n)
    if (votes[n] > votes[best]) best = n;
  Work.Store(FF7RT_SCAN_COPIES_AT, 2 * votes[best] >= bright ? names[best] : 0);
}

// A copy of the lamp at `place`, that way it faces `facing` (world), unless it is too far off to count.
void Add(float3 place, float3 facing) {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  if (!(distance(place, camera) < asfloat(Looks.Load(FF7RT_SCAN_ASK_AT + 28)))) return;
  uint n;
  Work.InterlockedAdd(FF7RT_SCAN_COPIES_AT + 4, 1, n);
  if (n >= FF7RT_SCAN_MOST_COPIES) return;
  const uint to = FF7RT_SCAN_COPIES_AT + 16 + n * FF7RT_SCAN_COPY_BYTES;
  Work.Store3(to, asuint(place));
  Work.Store3(to + 12, asuint(facing));
}

[numthreads(64, 1, 1)] void Copies(uint3 id : SV_DispatchThreadID) {
  const uint named = Work.Load(FF7RT_SCAN_COPIES_AT);
  if (named == 0 || named > instances || id.x >= instances || id.x + 1 == named) return;
  // The same mesh: its BLAS, and its first record (InstanceID, without the mask above it).
  const uint its = (named - 1) * 64, one = id.x * 64;
  const uint4 a = Instances.Load4(its + 48), b = Instances.Load4(one + 48);
  if (((a.x ^ b.x) & 0xFFFFFFu) != 0 || any(a.zw != b.zw)) return;
  const float4 a0 = asfloat(Instances.Load4(its)), a1 = asfloat(Instances.Load4(its + 16)),
               a2 = asfloat(Instances.Load4(its + 32));
  const float4 b0 = asfloat(Instances.Load4(one)), b1 = asfloat(Instances.Load4(one + 16)),
               b2 = asfloat(Instances.Load4(one + 32));
  // Where the lamp is in the mesh (the placements turn and move, and nothing else), and there in the other one.
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 at = asfloat(Looks.Load3(FF7RT_SCAN_ASK_AT)) + pre - float3(a0.w, a1.w, a2.w);
  const float3 facing = asfloat(Looks.Load3(FF7RT_SCAN_ASK_AT + 16));
  const float3 in_mesh = at.x * a0.xyz + at.y * a1.xyz + at.z * a2.xyz;
  const float3 faces = facing.x * a0.xyz + facing.y * a1.xyz + facing.z * a2.xyz;
  const float3 there = float3(dot(b0.xyz, in_mesh), dot(b1.xyz, in_mesh), dot(b2.xyz, in_mesh)) + float3(b0.w, b1.w, b2.w);
  Add(there - pre, float3(dot(b0.xyz, faces), dot(b1.xyz, faces), dot(b2.xyz, faces)));
}

// A prop of the game's table.
struct Prop {
  float3 x, y, z;        // its mesh's axes in the world, as long as it is scaled
  float3 place;          // cm
  float3 scale2;         // those lengths squared
  uint3 low, high;       // its mesh's box, to the bit
};
Prop PropAt(uint id) {
  const uint at = FF7RT_PLACES_AT + id * FF7RT_PLACE_BYTES;
  const float4 x = asfloat(Places.Load4(at)), y = asfloat(Places.Load4(at + 16)), z = asfloat(Places.Load4(at + 32));
  Prop p;
  p.x = x.xyz, p.y = y.xyz, p.z = z.xyz;
  p.place = float3(x.w, y.w, z.w);
  p.scale2 = max(float3(dot(p.x, p.x), dot(p.y, p.y), dot(p.z, p.z)), 1e-12);
  p.low = Places.Load3(at + 48), p.high = Places.Load3(at + 60);
  return p;
}
static const uint kPropBits = 14;  // FF7RT_PLACES_MOST of them

// The game's prop that the glass is of stands as the draw of the glass does. Where several do, the parts of one thing,
// it is the one with the smallest box that has the lamp in it.
[numthreads(64, 1, 1)] void Match(uint3 id : SV_DispatchThreadID) {
  const uint named = Work.Load(FF7RT_SCAN_COPIES_AT);
  if (named <= instances || id.x >= Places.Load(0)) return;
  const uint its = (named - 1) * 64;
  const float4 a0 = asfloat(Instances.Load4(its)), a1 = asfloat(Instances.Load4(its + 16)),
               a2 = asfloat(Instances.Load4(its + 32));
  const Prop p = PropAt(id.x);
  const float3 place = float3(a0.w, a1.w, a2.w) - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  if (!(distance(p.place, place) < 1) || any(abs(p.x - float3(a0.x, a1.x, a2.x)) > 1e-3) ||
      any(abs(p.y - float3(a0.y, a1.y, a2.y)) > 1e-3) || any(abs(p.z - float3(a0.z, a1.z, a2.z)) > 1e-3))
    return;
  const float3 at = asfloat(Looks.Load3(FF7RT_SCAN_ASK_AT)) - p.place;
  const float3 in_mesh = float3(dot(at, p.x), dot(at, p.y), dot(at, p.z)) / p.scale2;
  const float3 low = asfloat(p.low), high = asfloat(p.high), slack = 10 / sqrt(p.scale2);
  if (!(all(in_mesh > low - slack) && all(in_mesh < high + slack))) return;
  // (The box's size in 4,096ths of a doubling: the least of them wins, by its number where two are the same.)
  const float3 size = max(high - low, 1);
  const uint most = (1u << (32 - kPropBits)) - 1, large = uint(clamp(4096 * log2(size.x * size.y * size.z), 0, most - 1));
  Work.InterlockedMax(FF7RT_SCAN_COPIES_AT + 8, (most - large) << kPropBits | id.x);
}

// Props of one mesh have one box, to the last bit. One larger or smaller than the lamp's own is another kind of lamp.
[numthreads(64, 1, 1)] void PropCopies(uint3 id : SV_DispatchThreadID) {
  const uint match = Work.Load(FF7RT_SCAN_COPIES_AT + 8), its = match & ((1u << kPropBits) - 1);
  if (match == 0 || id.x == its || id.x >= Places.Load(0)) return;
  const Prop a = PropAt(its), b = PropAt(id.x);
  if (any(a.low != b.low) || any(a.high != b.high) || any(abs(b.scale2 - a.scale2) > 0.1 * a.scale2)) return;
  const float3 at = asfloat(Looks.Load3(FF7RT_SCAN_ASK_AT)) - a.place, facing = asfloat(Looks.Load3(FF7RT_SCAN_ASK_AT + 16));
  const float3 in_mesh = float3(dot(at, a.x), dot(at, a.y), dot(at, a.z)) / a.scale2;
  const float3 faces = float3(dot(facing, a.x), dot(facing, a.y), dot(facing, a.z)) / sqrt(a.scale2 * b.scale2);
  const float3 there = b.place + in_mesh.x * b.x + in_mesh.y * b.y + in_mesh.z * b.z;
  // (The same prop once more in the same place is no other lamp.)
  if (distance(there, at + a.place) < 1) return;
  Add(there, faces.x * b.x + faces.y * b.y + faces.z * b.z);
}
