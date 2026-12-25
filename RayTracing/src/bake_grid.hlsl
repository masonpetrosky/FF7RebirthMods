// The game's bake, read as its own SampleGI reads it (RenderQuantizedPrecomputedLightCS, docs/recon.md "The game's
// bake"), from the buffers it has bound at that dispatch:
//   Fill    our grid of it round the camera (bake_grid.h): how bright the bake is at a place from each side. A ray slips
//           through every gap between the rocks of a cave as the game's culling left them; only the bake knows that no
//           daylight gets there (bake_light.hlsli).
//   Exact   (tests, EXACT=1) SampleGI's own output at each pixel, for tests/bake_grid_test.cpp to hold against it.
// And as its composite shows it (SHOWN=1), from the buffers that one has bound. A probe has one colour for all its
// sides, so what SampleGI gives a floor under a blue sky has the red of the sand below. The composite takes the colour
// from pictures of the surroundings, one for each part of a level, and only how bright it is from the bake:
//   Vote        the sky's votes by that light (gi.hlsl, Calibrate).
//   ShownExact  (tests, EXACT=1) that light at each pixel, for tests/composite_test.cpp to hold against the game's.
// The bakes ("precomputed light environments") are a list, coarse and fine ones mixed: the first that has a place at a
// point is the point's. Each is a grid of blocks, a block one cube of 8 probes or many smaller ones, and a probe is a
// colour and six levels: how bright a surface there is that faces +x, +y, +z, -x, -y and -z. Between the 8 probes they
// go by the logarithm; a probe behind one of the cube's few occluding triangles counts for nothing.
// SPDX-License-Identifier: MIT

#include "bake_grid.h"
#include "sky_level.hlsli"
#include "view_layout.h"

struct Environment {    // 144 bytes
  int3 cells;           // its size in its own cells
  int block;            // log2 of a block's side in cells, plus 1
  float4 to_grid[4];    // the rows of what takes a place, relative to the environment's, to its grid
  float4 from_grid[4];  // (not read)
};
struct Probe {  // 32 bytes
  float3 position;  // relative to the environment's
  float unused;
  int unused2;
  int picture;  // which of its environment's shows what stands round it
  int cube;     // its distance cube, -1 none (none of the frames looked at has one)
  int unused3;
};
struct Cube {     // 48 bytes: eight probes round a cube of the grid
  int probes[8];  // -1: none in that corner
  int4 box;       // its first cell, and its side in cells in the last one's low byte
};
StructuredBuffer<Environment> Environments[] : register(t0, space20);
#if SHOWN
TextureCube<float4> Pictures[] : register(t0, space1);  // the surroundings, the more blurred the lower the level
#else
StructuredBuffer<float> Light[] : register(t0, space3);  // nine a probe: red, green, blue, the six levels
#endif
StructuredBuffer<Probe> Probes[] : register(t0, space5);
StructuredBuffer<Cube> Cubes[] : register(t0, space7);
StructuredBuffer<uint> Index[] : register(t0, space8);  // a block's cube, or its table of smaller ones
TextureCubeArray<float4> Distances[] : register(t0, space10);
Buffer<float> Triangles[] : register(t0, space11);
Buffer<uint> Occluders[] : register(t0, space12);  // a cube's triangles: their count (low byte) and where the list is
SamplerState LinearClamp : register(s0);

cbuffer Globals : register(b0) {
#if SHOWN
  float4 other[10];
#else
  float4 distant_view;
#endif
  int environments;
};
cbuffer View : register(b1) { float4 ViewRows[FF7RT_VIEW_ROWS]; };
cbuffer SceneInfo : register(b2) {  // PLESceneInfo
  int4 reflection_offsets[256];  // .x: an environment's first picture
  int4 cube_count[256];  // .x: an environment's cubes; its occluders' lists come after them
  float4 reflection_properties[256];  // .x: how bright a picture is, log2
  float4 places[256];  // xyz where an environment stands in the world; w's bits -2: not there
};

static const uint kNoCube = 0x0FFFFFFFu;
static const uint kNothing = 0xFFFFFFFFu;

struct Bake {
  bool found;
  float3 colour;
  float3 plus, minus;  // how bright facing +x, +y, +z and -x, -y, -z (nits: irradiance over pi)
};

// The environment and the cube of a point of the world, `local` and `grid` the point by them. False: no bake there.
bool CubeAt(float3 world, out uint environment, out uint cube, out float3 local, out float3 grid) {
  environment = 0;
  cube = kNoCube;
  local = grid = 0;
  const uint count = min(uint(max(environments, 0)), 256u);
  for (uint i = 0; i < count; ++i) {
    if (asint(places[i].w) == -2) continue;
    const Environment e = Environments[NonUniformResourceIndex(i)][0];
    local = world - places[i].xyz;
    grid = local.x * e.to_grid[0].xyz + local.y * e.to_grid[1].xyz + local.z * e.to_grid[2].xyz + e.to_grid[3].xyz;
    if (any(grid < 0) || any(grid >= float3(uint3(e.cells)))) continue;
    const uint shift = (uint(e.block) + 31u) & 31u, side = 1u << shift;
    const uint3 cell = uint3(floor(grid)), block = cell >> shift;
    const uint2 blocks = (side - 1u + uint2(e.cells.xy)) >> shift;
    const uint entry = Index[NonUniformResourceIndex(i)][(block.z * blocks.y + block.y) * blocks.x + block.x];
    if (entry == kNothing) continue;
    environment = i;
    cube = entry & kNoCube;
    const uint smaller = entry >> 28;
    if (smaller != 0) {
      const uint s = (uint(e.block) - smaller) & 31u;
      const uint3 k = (cell - (block << shift)) >> ((smaller + 31u) & 31u);
      const uint inner = Index[NonUniformResourceIndex(i)][cube + k.x + (k.y << s) + k.z * ((1u << s) << s)];
      cube = inner == kNothing ? kNoCube : inner & kNoCube;
    }
    return cube != kNoCube;
  }
  return false;
}

// Whether one of the cube's triangles stands between a point and a probe `distance` along `direction` from it.
bool Occluded(uint environment, uint list, float3 from, float3 direction, float distance) {
  const uint count = list & 255u, first = (list >> 8) + uint(cube_count[environment].x);
  for (uint t = 0; t < count; ++t) {
    const uint at = Occluders[NonUniformResourceIndex(environment)][first + t] * 9u;
    float v[9];
    [unroll] for (uint k = 0; k < 9; ++k) v[k] = Triangles[NonUniformResourceIndex(environment)][at + k];
    const float3 a = float3(v[0], v[1], v[2]), ab = float3(v[3], v[4], v[5]) - a, ac = float3(v[6], v[7], v[8]) - a;
    const float3 p = cross(direction, ac);
    const float d = dot(ab, p);
    if (d > -1e-6 && d < 1e-6) continue;
    const float3 s = from - a;
    const float u = dot(s, p) / d;
    if (u < 0 || u > 1) continue;
    const float3 q = cross(s, ab);
    const float w = dot(direction, q) / d;
    if (w < 0 || u + w > 1) continue;
    const float hit = dot(ac, q) / d;
    if (!(hit < 1e-6) && hit < distance) return true;
  }
  return false;
}

// How far through a cube a point of its grid is, 0 to 1 each way.
float3 Within(Cube c, float3 grid) { return saturate((grid - float3(uint3(c.box.xyz))) / float(uint(c.box.w) & 255u)); }

// How much the probe in a corner of its cube counts at `local`, the point `f` of the way through it.
float WeightOf(uint environment, uint list, Probe p, uint corner, float3 f, float3 local) {
  const float3 to = p.position - local;
  const float distance = length(to);
  const float3 direction = to * rsqrt(dot(to, to));
  const float3 side = float3(corner & 1u, (corner >> 1) & 1u, corner >> 2);
  const float3 share = lerp(1 - f, f, side);
  float weight = share.x * share.y * share.z;
  if (p.cube != -1) {
    const float2 mean =
        Distances[NonUniformResourceIndex(environment)].SampleLevel(LinearClamp, float4(-direction, p.cube), 0).xy * 100;
    if (distance >= mean.x + 1) {
      const float spread = abs(mean.x * mean.x - mean.y) + 1, beyond = distance - (mean.x + 1);
      weight *= spread / (spread + beyond * beyond);
    }
  }
  if ((list & 255u) != 0 && Occluded(environment, list, local, direction, distance)) weight = 0;
  return weight;
}

// The place in the world of a pixel of the view, by its depth.
float3 PlaceOf(uint2 in_view, float device_z) {
  const float2 uv = (in_view + 0.5) * ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].zw;
  const float4 clip = float4(uv.x * 2 - 1, 1 - uv.y * 2, device_z, 1);
  const uint m = FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD;
  const float4 h = clip.x * ViewRows[m] + clip.y * ViewRows[m + 1] + clip.z * ViewRows[m + 2] + ViewRows[m + 3];
  return h.xyz / h.w - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
}

#if !SHOWN

Bake BakeAt(float3 world) {
  Bake result;
  result.colour = result.plus = result.minus = 0;
  uint environment, cube;
  float3 local, grid;
  result.found = CubeAt(world, environment, cube, local, grid);
  if (!result.found) return result;
  const Cube c = Cubes[NonUniformResourceIndex(environment)][cube];
  const float3 f = Within(c, grid);
  const uint list = Occluders[NonUniformResourceIndex(environment)][cube];
  float3 colour = 0, plus = 0, minus = 0;
  float total = 0;
  for (uint corner = 0; corner < 8; ++corner) {
    const int probe = c.probes[corner];
    if (probe == -1) continue;
    const Probe p = Probes[NonUniformResourceIndex(environment)][probe];
    const float weight = WeightOf(environment, list, p, corner, f, local);
    float v[9];
    [unroll] for (uint k = 0; k < 9; ++k)
      v[k] = log2(max(1e-9, Light[NonUniformResourceIndex(environment)][uint(probe) * 9u + k])) * weight;
    colour += float3(v[0], v[1], v[2]);
    plus += float3(v[3], v[4], v[5]);
    minus += float3(v[6], v[7], v[8]);
    total += weight;
  }
  // (Every probe behind a triangle: the game takes the sums as they are, 0.)
  result.colour = total > 0 ? exp2(colour / total) : colour;
  result.plus = total > 0 ? exp2(plus / total) : plus;
  result.minus = total > 0 ? exp2(minus / total) : minus;
  return result;
}

#else

// The light round a place by the pictures there: what of it falls on a surface (`along`), and the mean of it all
// (`mean`), which the bake's level is held against.
struct Around {
  bool found;
  float3 along, mean;
};

float3 PictureLog(uint picture, float scale, float3 direction, float level) {
  const float3 light = Pictures[NonUniformResourceIndex(picture)].SampleLevel(LinearClamp, direction, level).rgb;
  return log2(max(1e-9, scale * light));
}

// `even`, 0 to 1: how much of the light gets to the surface from all sides alike.
Around AroundAt(float3 world, float3 normal, float even) {
  Around result;
  result.along = result.mean = 0;
  uint environment, cube;
  float3 local, grid;
  result.found = CubeAt(world, environment, cube, local, grid);
  if (!result.found) return result;
  const Cube c = Cubes[NonUniformResourceIndex(environment)][cube];
  const float3 f = Within(c, grid);
  const uint list = Occluders[NonUniformResourceIndex(environment)][cube];
  float3 along = 0, all_round = 0, mean = 0;
  float total = 0;
  for (uint corner = 0; corner < 8; ++corner) {
    const int probe = c.probes[corner];
    if (probe == -1) continue;
    const Probe p = Probes[NonUniformResourceIndex(environment)][probe];
    const float weight = WeightOf(environment, list, p, corner, f, local);
    if (!(weight > 0)) continue;
    const uint picture = uint(p.picture + reflection_offsets[environment].x);
    const float scale = exp2(reflection_properties[picture].x);
    along += weight * PictureLog(picture, scale, normal, 4);
    all_round += weight * PictureLog(picture, scale, float3(1, 0, 0), 7);
    mean += weight * PictureLog(picture, scale, normal, 8);
    total += weight;
  }
  result.found = total > 1e-4;
  if (!result.found) return result;
  result.along = lerp(exp2(along / total), exp2(all_round / total), even);
  result.mean = exp2(mean / total);
  return result;
}

// What the game shows of a bake `b`: as bright as that is and coloured by the pictures. Where it is far brighter or
// darker than they are, it is another light than theirs and keeps its own colour.
float3 ShownLight(float3 b, Around around) {
  const float y = Luminance(b), mean = Luminance(around.mean);
  if (!around.found || !(y > 0) || !(mean > 0)) return b;
  const float apart = (y / mean - 1) * (y / mean - 1);
  return lerp(around.along, b * (Luminance(around.along) / y), saturate(apart / (apart + 0.25))) * (y / mean);
}

#endif

#if EXACT || SHOWN

Texture2D<float> Depth : register(t0);
Texture2D<float4> GBufferA : register(t1);
Texture2D<float4> GBufferB : register(t2);
Texture2D<float4> GBufferD : register(t3);

#endif

#if EXACT

// Three float4 a pixel: what SampleGI writes into B, before the exposure (w 1 where it has a bake); the point (cm) and
// how bright a surface like its own is there (nits); its normal. ShownExact: what the composite makes of B (w 1 where
// it has pictures), and Around's two.
RWByteAddressBuffer Out : register(u0);
cbuffer ExactConstants : register(b0, space99) {
  uint2 size;
  float pre_exposure;
};

#if SHOWN

Texture2D<float4> EnvironmentIrradianceB : register(t4);

[numthreads(8, 8, 1)] void ShownExact(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const uint2 pixel = id.xy + uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const uint model = uint(round(GBufferB[pixel].a * 255.0)) & 15u;
  const float device_z = Depth[pixel];
  float4 light = 0;
  Around around;
  around.found = false;
  around.along = around.mean = 0;
  if (model != 0 && device_z > 0) {
    around = AroundAt(PlaceOf(id.xy, device_z), normalize(GBufferA[pixel].xyz * 2 - 1),
                      model == 1 ? GBufferD[pixel].z : 0);
    light = float4(ShownLight(EnvironmentIrradianceB[pixel].rgb / pre_exposure, around), around.found ? 1 : 0);
  }
  const uint at = (id.y * size.x + id.x) * 48;
  Out.Store4(at, asuint(light));
  Out.Store4(at + 16, asuint(float4(around.along, 0)));
  Out.Store4(at + 32, asuint(float4(around.mean, 0)));
}

#else

[numthreads(8, 8, 1)] void Exact(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= size)) return;
  const uint2 pixel = id.xy + uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const float4 b = GBufferB[pixel];
  const uint model = uint(round(b.a * 255.0)) & 15u;
  float4 light = 0, place = 0, facing = 0;
  const float device_z = Depth[pixel];
  if (model != 0 && device_z > 0) {
    const float3 world = PlaceOf(id.xy, device_z);
    const float3 n = normalize(GBufferA[pixel].xyz * 2 - 1);
    const Bake bake = BakeAt(world);
    facing.xyz = n;
    place.xyz = world;
    if (bake.found) {
      const float3 up = saturate(n), down = saturate(-n);
      const float level = dot(bake.plus, up * up) + dot(bake.minus, down * down);
      const float y = Luminance(bake.colour);
      const float3 lit = y > 0 ? bake.colour * (level / y) : 0;
      light = float4(model == 1 ? lerp(lit, bake.colour, GBufferD[pixel].z) : lit, 1);
      place.w = level;
    }
  }
  const uint at = (id.y * size.x + id.x) * 48;
  Out.Store4(at, asuint(light));
  Out.Store4(at + 16, asuint(place));
  Out.Store4(at + 32, asuint(facing));
}

#endif  // SHOWN

#elif SHOWN

RWByteAddressBuffer Votes : register(u0);                      // the sky's (sky_level.hlsli)
cbuffer VoteConstants : register(b0, space99) { uint2 cast; };  // the records across and down

// The votes that Calibrate left for here: each surface's by the light that the game shows on it.
[numthreads(8, 8, 1)] void Vote(uint3 id : SV_DispatchThreadID) {
  if (any(id.xy >= cast)) return;
  const uint record = VoteAt(id.xy);
  const uint4 bake = Votes.Load4(record), ours = Votes.Load4(record + 16);
  if (bake.w == kNoVote) return;
  const uint2 pixel = uint2(bake.w & 0xFFFFu, bake.w >> 16);
  const uint model = uint(round(GBufferB[pixel].a * 255.0)) & 15u;
  const float device_z = Depth[pixel];
  if (!(device_z > 0) || model == 9) return;  // (an eye: the composite has another normal for it)
  const Around around = AroundAt(PlaceOf(pixel - uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy), device_z),
                                 normalize(GBufferA[pixel].xyz * 2 - 1), model == 1 ? GBufferD[pixel].z : 0);
  CastVote(Votes, ShownLight(asfloat(bake.xyz), around), asfloat(ours.xyz), asfloat(ours.w));
}

#else

RWByteAddressBuffer Grid : register(u0);  // the sky's buffer, the grid behind its words (bake_grid.h)
cbuffer GridConstants : register(b0, space99) {
  uint frame;
  uint flags;  // kGridWholeGrid, kGridAfresh
};

#include "bake_cells.hlsli"

uint Code(float nits) {
  return uint(clamp(round((log2(max(nits, 1e-9)) + kGridFloor) * (254.0 / kGridStops)), 0.0, 254.0)) + 1u;
}

// The bake along the camera's view, level, for the log (bake_grid.h, kGridAheadAt), from the cells as they are.
void Ahead(float3 camera) {
  const uint m = FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD;
  const float4 before = 0.5 * ViewRows[m + 2] + ViewRows[m + 3];
  const float3 view = before.xyz / before.w - ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const float3 d = normalize(float3(view.xy, 1e-6));
  for (uint i = 0; i < kGridAhead; ++i) {
    const float3 at = camera + d * (i == 0 ? 0.0 : 100 * exp2(float(i) - 1));
    float nits = 0;
    for (uint level = 0; level < kGridLevels; ++level) {
      const int3 cell = int3(floor(at / GridCellCm(level)));
      const uint2 word = Grid.Load2(GridAddress(level, cell));
      if ((word.y >> 16) != GridTag(cell)) continue;
      nits = GridBaked(word) ? GridLevel(word, d) : -1;
      break;
    }
    Grid.Store(kGridAheadAt + 4 * i, asuint(nits));
  }
}

[numthreads(4, 4, 4)] void Fill(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const bool whole = (flags & kGridWholeGrid) != 0;
  // Which block: in a frame's part of them each group has 16 to itself, a different one of them each frame.
  const uint index = whole ? group.x : group.x * kGridTurns + ((frame + group.x * 5u) & (kGridTurns - 1u));
  const uint level = index / kGridBlocks, block = index % kGridBlocks;
  const uint across = kGridWide / 4u;
  const uint3 slot = uint3(block % across, (block / across) % across, block / (across * across)) * 4u + thread;
  const float size = GridCellCm(level);
  const float3 camera =
      ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  if (group.x == 0 && all(thread == 0)) Ahead(camera);
  // The cell of the grid round the camera that has its place in this slot.
  const int3 wide = int3(kGridWide, kGridWide, kGridHigh);
  const int3 first = int3(floor(camera / size)) - wide / 2;
  const int3 cell = first + ((int3(slot) - first) & (wide - 1));
  const uint at = GridAddress(level, cell), tag = GridTag(cell);
  const bool turn = !whole && ((frame / kGridTurns + index * 7u) & (kGridRefresh - 1u)) == 0;
  if (!turn && (flags & kGridAfresh) == 0 && (Grid.Load(at + 4) >> 16) == tag) return;
  const Bake bake = BakeAt((float3(cell) + 0.5) * size);
  uint2 word = uint2(0, tag << 16);
  if (bake.found) {
    word.x = Code(bake.plus.x) | Code(bake.plus.y) << 8 | Code(bake.plus.z) << 16 | Code(bake.minus.x) << 24;
    word.y |= Code(bake.minus.y) | Code(bake.minus.z) << 8;
  }
  Grid.Store2(at, word);
}

#endif
