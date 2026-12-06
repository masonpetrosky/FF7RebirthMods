// The bake's level, our shape (docs/plan.md, stage 6, "The bake's level, our shape"): indoors the game's bake is our
// light plus a near constant floor (the hall 2.17x ours; ours + a floor a 512 px region fits it at 0.14 / 0.37 per
// tile, ours x a gain at 0.24 / 0.57), and the rooms' exposure was tuned against it. The floor is held in the world:
// cells of kFloorCell round the camera (kFloorDims, toroidal: a cell's key its world coordinates, a cell whose key is
// not the one the window expects taken afresh), each its colour (absolute: E / pi) and whether it holds one. Each
// frame the RR form's PixelLight adds the floor at its pixel where its ray met nothing within kFloorOcclusion, and, on
// a 4 x 4 stride turning a frame, into its cell the bake (B as SampleGI wrote it) minus its own light and how much of
// it its rays left open; then (probes.hlsl) FloorUpdate sets each cell's floor to the sums' difference over their open
// share, blended over frames (kFloorKeep): our light + the floor x its openness then averages to the bake. (Fitted
// against our cascades' light instead, the floor was a quarter short: our light is ~0.75x theirs indoors, near the
// reference, and the openness cut the rest; ours + it 0.66x the bake.)
// Two floors a cell: the environment's, and the characters' and props' (channel 1: fitted from their pixels alone, whose
// far light comes from the cascades: on the environment's floor they ran 1.17-1.38x the bake while it sat at 0.985x;
// where a cell holds none of theirs, the environment's).
// The buffer (u9; probes.cpp, RecordFloor): 16 bytes, then a cell 48 bytes (key int3; the environment's floor float3,
// its weight; the characters' floor float3, its weight; -), then a cell 64 bytes of this frame's sums, a channel 32
// (the difference int3 in kFloorScale fixed point, the count, the openness in 1/256, -).
// Include after probes_common.hlsli.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_FLOOR_HLSLI
#define FF7RT_FLOOR_HLSLI

static const float kFloorCell = 200;  // cm (4 m: no smoother outdoors, the hall 0.117 against 0.089)
static const int3 kFloorDims = int3(64, 64, 32);  // +-64 m across, +-32 m up and down (+-32 m left the far deck without one)
static const uint kFloorCells = 64 * 64 * 32;
static const float kFloorScale = 4;      // the difference's fixed point (a 4 x 4 stride keeps a cell's sum within int)
static const float kFloorClamp = 8192;   // a pixel's difference at most (absolute)
static const float kFloorKeep = 0.98;    // a cell's floor: at least this share its last (0.95: 3.8% a frame at the 90th)
static const float kFloorFullCount = 64;  // a frame's fit from this many pixels or more moves a cell's floor fully
static const float kFloorOcclusion = 100;  // cm: the floor reaches a pixel along a ray that meets nothing this near

uint FloorCellAt(uint i) { return 16 + i * 48; }
uint FloorSumsAt(uint i, uint channel) { return 16 + kFloorCells * 48 + i * 64 + channel * 32; }
uint FloorValueAt(uint channel) { return channel == 0 ? 12 : 28; }  // within a cell: the floor, its weight 12 past it

int3 FloorCameraCell() {
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  return int3(floor(camera / kFloorCell));
}

// The window's index of world cell `cell`; false outside the window round the camera.
bool FloorIndex(int3 cell, out uint i) {
  i = 0;
  const int3 rel = cell - (FloorCameraCell() - kFloorDims / 2);
  if (any(rel < 0) || any(rel >= kFloorDims)) return false;
  const int3 m = ((cell % kFloorDims) + kFloorDims) % kFloorDims;
  i = (uint(m.z) * kFloorDims.y + uint(m.y)) * kFloorDims.x + uint(m.x);
  return true;
}

// The world cell the window puts at index i.
int3 FloorExpectedCell(uint i) {
  const int3 m = int3(i % kFloorDims.x, (i / kFloorDims.x) % kFloorDims.y, i / (kFloorDims.x * kFloorDims.y));
  const int3 base = FloorCameraCell() - kFloorDims / 2;
  return base + ((m - base) % kFloorDims + kFloorDims) % kFloorDims;
}

// The floor of `channel` at a world point, at least 0: trilinear between the cells' centres over the cells that hold
// one (a cell behind a wall sees no pixel and holds none; counted as none, it halved the floor on the walls: 0.72x the
// bake); the characters' channel where none of its cells holds one: the environment's.
float3 FloorOf(float3 world, uint channel, out bool found) {
  const float3 p = world / kFloorCell - 0.5;
  const int3 base = int3(floor(p));
  const float3 f = p - float3(base);
  float3 sum = 0;
  float weights = 0;
  [unroll] for (uint k = 0; k < 8; ++k) {
    const int3 o = int3(k & 1u, (k >> 1) & 1u, k >> 2);
    const int3 cell = base + o;
    uint i;
    if (!FloorIndex(cell, i)) continue;
    const uint at = FloorCellAt(i);
    if (any(int3(ScreenProbes.Load3(at)) != cell)) continue;
    const float4 v = asfloat(ScreenProbes.Load4(at + FloorValueAt(channel)));
    if (!(v.w > 0)) continue;
    const float3 w3 = lerp(1 - f, f, float3(o));
    const float w = w3.x * w3.y * w3.z;
    sum += w * max(0.0, v.xyz);
    weights += w;
  }
  found = weights > 1e-4;
  return found ? sum / weights : 0;
}
float3 FloorAt(float3 world, uint channel = 0) {
  bool found;
  const float3 f = FloorOf(world, channel, found);
  return found || channel == 0 ? f : FloorOf(world, 0, found);
}

// Compact worklist after the floor's cells & sums in the same u9 buffer (probes.hlsl PixelLight -> PixelLightExtra):
// count at kPixelListCountAt (16 bytes), packed (x | y<<15 | channel<<30 | a prop's detail pixel<<31) at kPixelListAt.
static const uint kFloorBytes = 16 + kFloorCells * 112;
static const uint kPixelListCountAt = kFloorBytes;
static const uint kPixelListAt = kFloorBytes + 16;
static const uint kPixelExtraGroupsWide = 1024;

#endif  // FF7RT_FLOOR_HLSLI
