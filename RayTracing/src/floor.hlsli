// The bake's level, our shape (docs/plan.md, stage 6, "The bake's level, our shape"): indoors the game's bake is our
// light plus a near constant floor (the hall 2.17x ours; ours + a floor a 512 px region fits it at 0.14 / 0.37 per
// tile, ours x a gain at 0.24 / 0.57), and the rooms' exposure was tuned against it. The floor is held in the world:
// cells of kFloorCell round the camera (kFloorDims, toroidal: a cell's key its world coordinates, a cell whose key is
// not the one the window expects taken afresh), each a colour (absolute: E / pi) and whether it holds one in each of
// its slots: the environment's floor by the way a surface faces (FloorBin) and the characters' and props'. Each frame
// the RR form's PixelLight adds the floor at its pixel where its ray met nothing within kFloorOcclusion, and into its
// cell's slot the bake (B as SampleGI wrote it) minus its own light, times how much of it its rays left open
// (FloorFitSample), and that openness, at every environment pixel (the characters' and props' on a 4 x 4 stride
// turning a frame); then (probes.hlsl) FloorUpdate takes the sums' difference over their openness as the frame's fit,
// the open pixels' own shortfall, and sets each slot's floor to the mean of its frames' fits (the newest kFloorMemory
// frames'), so our light + the floor then averages to the bake where the rays are open, over every surface the cell
// has shown, whichever view showed it. Blended 2% a frame toward the frame's fit until session 112, a cell's floor
// followed the surfaces in view: a look away and back found it moved and it drifted back over 2-3 s (docs/plan.md,
// "Light that comes back with the view"). (Fitted against our cascades' light instead, the floor was a quarter short:
// our light is ~0.75x theirs indoors, near the reference, and the openness cut the rest; ours + it 0.66x the bake.)
// One environment floor a cell, fitted at one pixel in 16 a frame, until 2026-12-12: a cell holds floors, walls and
// furniture whose shortfalls differ, a turn changed the mix it showed, and a cell little seen gathered few samples;
// its floor moved for seconds after a turn, and Ray Reconstruction, which keeps our light's history for 1-2 s, held
// each step of it (docs/plan.md, "Our noise after a turn": the first look 7.5% of the still tiles off at 1 s, 3.5%
// with each cell's floor held). Fitted as now, 8.8% against 11.2%, and a slot held does no better; a slot's memory
// of 48 or 16 frames does worse (10.4%, 10.6%: what it then follows is the view's mix).
// Until 2026-12-09 a pixel's whole difference went in whatever its openness, the cell's floor the sum over the
// openness: the closed pixels' shortfall (the bake has no shade of the things a metre round a pixel) was handed to
// the open ones, up to 20x where a cell was 5% open. A wall our scene still held a coarse mesh over (its rays all
// closed) built that up, and flashed when the finer mesh came: 3x to 40x its light for a frame, gone at 2% a frame
// (the films of session 110).
// Two channels a cell: the environment's (its kFloorBins slots), and the characters' and props' (channel 1, one slot:
// fitted from their pixels alone, whose far light comes from the cascades: on the environment's floor they ran
// 1.17-1.38x the bake while it sat at 0.985x; where a cell holds none of theirs, the environment's).
// The buffer (u9; probes.cpp, RecordFloor): 16 bytes, then a cell kFloorCellBytes (key int3, -; each slot's floor
// float3 and its weight), then each cell's slots' sums of this frame, kFloorSumBytes a slot (the difference in
// kFloorScale fixed point, 64 bits a channel as two words, low first; the count; the openness in 1/256).
// Include after probes_common.hlsli.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_FLOOR_HLSLI
#define FF7RT_FLOOR_HLSLI

#include "glow_shared.h"
#include "probes_shared.h"

static const float kFloorCell = 200;  // cm (4 m: no smoother outdoors, the hall 0.117 against 0.089)
static const int3 kFloorDims = int3(64, 64, 32);  // +-64 m across, +-32 m up and down (+-32 m left the far deck without one)
static const float kFloorScale = 4;      // the difference's fixed point
static const float kFloorClamp = 8192;   // a pixel's difference at most (absolute)
static const float kFloorMemory = 600;    // a slot's floor: the mean of its newest this many frames' fits
// A frame's fit from this much openness or more counts as a whole frame's, and none from less than kFloorFitOpen: the
// environment's from every pixel, the characters' and props' (channel 1) from one in 16 (FloorFullCount, FloorFitOpen).
static const float kFloorFullCount = 1024;
static const float kFloorFitOpen = 8;
static const float kFloorOcclusion = 100;  // cm: the floor reaches a pixel along a ray that meets nothing this near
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

uint FloorCellAt(uint i) { return 16 + i * kFloorCellBytes; }
uint FloorSumsAt(uint i, uint slot) { return 16 + kFloorCells * kFloorCellBytes + (i * kFloorSlots + slot) * kFloorSumBytes; }
uint FloorValueAt(uint slot) { return 16 + slot * 16; }  // within a cell: the slot's floor, its weight 12 past it
float FloorFullCount(uint slot) { return slot < kFloorBins ? kFloorFullCount : kFloorFullCount / 16; }
float FloorFitOpen(uint slot) { return slot < kFloorBins ? kFloorFitOpen : kFloorFitOpen / 16; }

// The environment's slot for a surface facing `n` (world): its main axis, and which way along it (the bounce cache's
// six cells a point).
uint FloorBin(float3 n) {
  const float3 a = abs(n);
  const uint axis = a.x >= a.y && a.x >= a.z ? 0u : a.y >= a.z ? 1u : 2u;
  return axis * 2u + (n[axis] < 0.0 ? 1u : 0u);
}
uint FloorSlot(uint channel, float3 n) { return channel == 0u ? FloorBin(n) : kFloorBins; }

// A signed value added to a 64-bit sum held as two words (low, high), exactly: the low word's carry and the value's sign
// go into the high word. A cell's sum over every pixel can pass an int's range where its differences are large.
void FloorAdd64(uint at, int v) {
  if (v == 0) return;
  uint was;
  WorkBuf.InterlockedAdd(at, asuint(v), was);
  const uint high = (was + asuint(v) < was ? 1u : 0u) + (v < 0 ? 0xFFFFFFFFu : 0u);
  if (high != 0u) WorkBuf.InterlockedAdd(at + 4, high);
}
float FloorRead64(uint low, uint high) { return float(asint(high)) * 4294967296.0 + float(low); }

// A sample of a slot's fit (FloorFitSample's `diff`, its openness, and whether it counts as a pixel: the glow pass's
// part of a pixel's sample does not) into the cell's sums, where `valid`. The wave's lanes of one cell and slot are
// summed first, one lane adding them (every pixel of a view samples, most of a wave in one cell).
void FloorFitAdd(bool valid, uint cell, uint slot, float3 diff, float open, bool count) {
  const int3 q = valid ? int3(round(diff * kFloorScale)) : int3(0, 0, 0);
  const uint o = valid ? uint(round(open * 256.0)) : 0u;
  const uint key = cell * kFloorSlots + slot;
  bool todo = valid;
  [loop] while (WaveActiveAnyTrue(todo)) {
    if (todo) {
      const uint first = WaveReadLaneFirst(key);
      const bool mine = key == first;
      const int3 s = WaveActiveSum(mine ? q : int3(0, 0, 0));
      const uint so = WaveActiveSum(mine ? o : 0u), sn = WaveActiveCountBits(mine && count);
      if (WaveIsFirstLane()) {
        const uint at = FloorSumsAt(first / kFloorSlots, first % kFloorSlots);
        FloorAdd64(at, s.x);
        FloorAdd64(at + 8, s.y);
        FloorAdd64(at + 16, s.z);
        if (sn != 0u) WorkBuf.InterlockedAdd(at + 24, sn);
        if (so != 0u) WorkBuf.InterlockedAdd(at + 28, so);
      }
      todo = !mine;
    }
  }
}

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

// The floor of slot `slot` at a world point, at least 0: trilinear between the cells' centres over the cells that hold
// one (a cell behind a wall sees no pixel and holds none; counted as none, it halved the floor on the walls: 0.72x the
// bake). `slot` kFloorSlots: a cell's environment slots' mean, for a way of facing no cell round the point has shown.
float3 FloorOf(float3 world, uint slot, out bool found) {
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
    float4 v = 0;
    if (slot < kFloorSlots) {
      v = asfloat(WorkBuf.Load4(at + FloorValueAt(slot)));
    } else {
      [unroll] for (uint b = 0; b < kFloorBins; ++b) {
        const float4 bv = asfloat(WorkBuf.Load4(at + FloorValueAt(b)));
        if (bv.w > 0) v += float4(max(0.0, bv.xyz), 1);
      }
      v.xyz /= max(v.w, 1.0);
    }
    if (!(v.w > 0)) continue;
    const float3 w3 = lerp(1 - f, f, float3(o));
    const float w = w3.x * w3.y * w3.z;
    sum += w * max(0.0, v.xyz);
    weights += w;
  }
  found = weights > 1e-4;
  return found ? sum / weights : 0;
}
// The floor of `channel` at a world point on a surface facing `n`: the environment's slot for that way of facing (where
// no cell round it holds one, the cells' environment slots' mean); the characters' where a cell round it holds theirs,
// else the environment's.
float3 FloorAt(float3 world, float3 n, uint channel = 0) {
  bool found;
  if (channel != 0u) {
    const float3 f = FloorOf(world, kFloorBins, found);
    if (found) return f;
  }
  const float3 f = FloorOf(world, FloorBin(n), found);
  return found ? f : FloorOf(world, kFloorSlots, found);
}

// Compact worklist after the floor's cells & sums in the same u9 buffer (probes.hlsl PixelLight -> PixelLightExtra):
// count at kPixelListCountAt (16 bytes), the pixel pass's glow counts at kGlowSeenAt (glow_shared.h's), packed
// (x | y<<15 | channel<<30 | a prop's detail pixel<<31) at kPixelListAt (probes.cpp's kPixelListOffset the same).
static const uint kFloorBytes = 16 + kFloorCells * (kFloorCellBytes + kFloorSlots * kFloorSumBytes);
static const uint kPixelListCountAt = kFloorBytes;
static const uint kGlowSeenAt = kFloorBytes + 16;
static const uint kPixelListAt = kGlowSeenAt + FF7RT_GLOW_SEEN_BYTES;
// R4 (path_indirect.hlsl's PathGlow), after the path-traced passes' two lists (n_pixels words each): each pixel's glow
// start, 8 bytes {its rays' start less its surface, x and y in halves; z in a half and in the high half the bake's
// luminance over the exposure, its low four bits the floor's fit (GlowFitBits), bit 31 set where the pixel takes a
// glow sample (none: 0)} (sized by probes.cpp's RecordPathIndirect).
uint GlowStartAt(uint n_pixels, uint idx) { return kPixelListAt + n_pixels * 8u + idx * 8u; }
// A pixel's floor fit for the glow pass, in the low four bits of its start's bake (a half: its least 4 bits of 10):
// bit 0 where the base pass took the pixel's sample with its first ray open, the glow sample's light then taken off
// the same cell's slot (bits 1-3), as the pixel's own light (the sums are linear: the base pass's part and the glow's
// add up to the pixel's whole sample).
uint GlowFitBits(bool open, uint slot) { return open ? 1u | (slot << 1) : 0u; }

#endif  // FF7RT_FLOOR_HLSLI
