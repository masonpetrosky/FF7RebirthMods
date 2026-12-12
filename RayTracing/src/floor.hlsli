// The bake's level, our shape (docs/plan.md, stage 6, "The bake's level, our shape"): indoors the game's bake is our
// light plus a near constant floor (the hall 2.17x ours; ours + a floor a 512 px region fits it at 0.14 / 0.37 per
// tile, ours x a gain at 0.24 / 0.57), and the rooms' exposure was tuned against it. The floor is held in the world:
// cells of kFloorCell round the camera (kFloorDims, toroidal: a cell's key its world coordinates, a cell whose key is
// not the one the window expects taken afresh), each its colour (absolute: E / pi) and whether it holds one. Each
// frame the RR form's PixelLight adds the floor at its pixel where its ray met nothing within kFloorOcclusion, and, on
// a 4 x 4 stride turning a frame, into its cell the bake (B as SampleGI wrote it) minus its own light, times how much
// of it its rays left open (FloorFitSample), and that openness; then (probes.hlsl) FloorUpdate takes the sums'
// difference over their openness as the frame's fit, the open pixels' own shortfall, and sets each cell's floor to the
// mean of its frames' fits (the newest kFloorMemory frames'), so our light + the floor then averages to the bake where
// the rays are open, over every surface the cell has shown, whichever view showed it. Blended 2% a frame toward the
// frame's fit until session 112, a cell's floor followed the surfaces in view: a look away and back found it moved and
// it drifted back over 2-3 s (docs/plan.md, "Light that comes back with the view"). (Fitted against our cascades' light
// instead, the floor was a quarter short: our light is ~0.75x theirs indoors, near the reference, and the openness cut
// the rest; ours + it 0.66x the bake.)
// Until 2026-12-09 a pixel's whole difference went in whatever its openness, the cell's floor the sum over the
// openness: the closed pixels' shortfall (the bake has no shade of the things a metre round a pixel) was handed to
// the open ones, up to 20x where a cell was 5% open. A wall our scene still held a coarse mesh over (its rays all
// closed) built that up, and flashed when the finer mesh came: 3x to 40x its light for a frame, gone at 2% a frame
// (the films of session 110).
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

#include "glow_shared.h"
#include "probes_shared.h"

static const float kFloorCell = 200;  // cm (4 m: no smoother outdoors, the hall 0.117 against 0.089)
static const int3 kFloorDims = int3(64, 64, 32);  // +-64 m across, +-32 m up and down (+-32 m left the far deck without one)
static const float kFloorScale = 4;      // the difference's fixed point (a 4 x 4 stride keeps a cell's sum within int)
static const float kFloorClamp = 8192;   // a pixel's difference at most (absolute)
static const float kFloorMemory = 600;    // a cell's floor: the mean of its newest this many frames' fits
static const float kFloorFullCount = 64;  // a frame's fit from this much openness or more counts as a whole frame's
static const float kFloorOcclusion = 100;  // cm: the floor reaches a pixel along a ray that meets nothing this near
static const float kFloorFitOpen = 0.5;    // a frame's fit needs this much openness summed over its pixels
static const uint kFloorHoldTest = 128;  // bounce_flags (tests, bounce_test 32): a cell's floor held once it has one

// What the floor counts for along an open ray, the environment's and the characters' and props', in both modes
// (FloorAt is added on open rays alone: crevices, corners and contact shadows keep the rays' own shade). Over 1: a
// pixel whose rays are closed gets none, and what its rays meet is lit by our light alone, so with the open pixels'
// own shortfall (1.0) a 64 px tile's diffuse light sits under the bake: the median tile -0.080 in Kalm, -0.008 in the
// bar, -0.139 on the deck. At 1.20 it is -0.034, +0.070, -0.028 (probes_test --pt-reference, "as installed"), the
// characters' and props' at 1.40 -0.082, +0.166, +0.031 (the bar's by our own light: +0.146 at 1.15), and through
// Ray Reconstruction the whole view is 0.95, 0.99 and 0.88 of the game's own (tools/verify_pt_offline.py; the fit
// before, at 0.85 and 0.95 in the path-traced mode: 0.96, 0.95, 0.82).
static const float kEnvFloorGain = 1.20;
static const float kCharFloorGain = 1.40;
float FloorGain(uint channel) { return channel == 0u ? kEnvFloorGain : kCharFloorGain; }

// B holding the game's bake: SampleGI's alpha is 1 on the surfaces it lights (0 on the sky) and every write of ours
// is 2, so a pixel it did not write this frame holds our own output, which the floor's fit must never take for a
// bake (2026-12-11: the hall run whose environment whitened; the health lines count such pixels, Health's ours).
bool GameBake(float4 bake) { return bake.a != 0.0 && bake.a < 1.5; }

// A pixel's sample of the fit, for its cell's sums: its difference from the bake as far as its rays were open (0-1, or
// a single ray's weight).
float3 FloorFitSample(float3 bake, float3 light, float open) {
  return clamp(bake - light, -kFloorClamp, kFloorClamp) * open;
}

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
    if (any(int3(WorkBuf.Load3(at)) != cell)) continue;
    const float4 v = asfloat(WorkBuf.Load4(at + FloorValueAt(channel)));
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
// count at kPixelListCountAt (16 bytes), the pixel pass's glow counts at kGlowSeenAt (glow_shared.h's), packed
// (x | y<<15 | channel<<30 | a prop's detail pixel<<31) at kPixelListAt (probes.cpp's kPixelListOffset the same).
static const uint kFloorBytes = 16 + kFloorCells * 112;
static const uint kPixelListCountAt = kFloorBytes;
static const uint kGlowSeenAt = kFloorBytes + 16;
static const uint kPixelListAt = kGlowSeenAt + FF7RT_GLOW_SEEN_BYTES;
// R4 (path_indirect.hlsl's PathGlow), after the path-traced passes' two lists (n_pixels words each): each pixel's glow
// start, 8 bytes {its rays' start less its surface, x and y in halves; z in a half and in the high half the bake's
// luminance over the exposure, bit 31 set where the pixel takes a glow sample (none: 0)}; then each 4x4 block's fit
// pixel's fit for the glow pass to finish, 20 bytes {the bake less the pixel's light without the glow (3 floats), the
// pixel's open share, its cell (0xFFFFFFFF: no fit)} (sized by probes.cpp's RecordPathIndirect).
uint GlowStartAt(uint n_pixels, uint idx) { return kPixelListAt + n_pixels * 8u + idx * 8u; }
uint GlowFitAt(uint n_pixels, uint2 rect_size, uint2 id) {
  return kPixelListAt + n_pixels * 16u + ((id.y >> 2) * ((rect_size.x + 3u) >> 2) + (id.x >> 2)) * 20u;
}

#endif  // FF7RT_FLOOR_HLSLI
