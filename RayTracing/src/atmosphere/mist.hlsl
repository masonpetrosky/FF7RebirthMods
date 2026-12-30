// The game's mist into a grid of the world round the camera (mist.h), for our rays (mist.hlsli).
//
// The game keeps its mist in a volume that follows the camera's view, 200 m deep: at each point the light the mist sends
// toward the camera and what it takes from the light behind, walls or no walls between (docs/recon.md, "The game's
// mist"). A ray of ours leaves that view as soon as it turns up, so each cell of ours that lies in it takes over what
// the volume has there, and keeps it when the camera looks elsewhere.
// SPDX-License-Identifier: MIT

#include "atmosphere/mist.h"
#include "gpu/view_layout.h"

Texture3D<float4> LightScatteringA : register(t0);  // the light a centimetre of mist sends on, times the exposure
Texture3D<float4> LightScatteringB : register(t1);  // what a centimetre takes: rgb swallowed, a scattered (natural log)
SamplerState Clamp : register(s0);
RWByteAddressBuffer Grid : register(u0);  // the sky's buffer, the mist behind the level's shadow map
cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS_MIST];
};
cbuffer MistConstants : register(b0, space99) {
  uint frame;
  uint flags;  // kMistAtOnce, kMistAfresh
};

// The part of a cell that is new each frame. The game's volume is steady over some frames as it is; ours looks at
// another point of the cell each time, and so finds the mean over it.
static const float kNewPart = 1.0 / 8;

uint PackLight(float3 c) {
  c = clamp(c, 0.0, 65408.0);
  const float most = max(max(c.r, c.g), max(c.b, 1.0 / 65536));
  int e = max(-16, int(floor(log2(most)))) + 16;
  float unit = exp2(float(e) - 24);
  if (round(most / unit) > 511) {
    ++e;
    unit *= 2;
  }
  const uint3 m = uint3(round(c / unit));
  return m.r | m.g << 9 | m.b << 18 | uint(e) << 27;
}

float3 UnpackLight(uint v) {
  return float3(v & 511u, (v >> 9) & 511u, (v >> 18) & 511u) * exp2(float(v >> 27) - 24);
}

// A point in the cell, another each frame (R3's sequence, begun elsewhere in each cell).
float3 Within(int3 cell) {
  const uint3 c = uint3(cell);
  const float start = frac(52.9829189 * frac(dot(float3(c & 1023u), float3(0.06711056, 0.00583715, 0.0314159))));
  return frac(start + float(frame & 1023u) * float3(0.8191725, 0.6710436, 0.5497005));
}

[numthreads(4, 4, 4)] void Fill(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint across = kMistWide / 4u, blocks = kMistCells / 64u;
  const uint level = group.x / blocks, block = group.x % blocks;
  const int3 slot = int3(uint3(block % across, (block / across) % across, block / (across * across)) * 4u + thread);
  const float size = MistCellCm(level);
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - pre;
  // The cell of the world that has this place now: the one within half the grid of the camera's.
  const int3 wide = int3(kMistWide, kMistWide, kMistHigh);
  const int3 low = int3(floor(camera / size)) - wide / 2;
  const int3 cell = low + ((slot - low) & (wide - 1));

  const uint at = MistAddress(level, cell), tag = MistTag(cell);
  const uint2 before = Grid.Load2(at);
  const bool known = (before.y >> 16) == tag;

  // Where the game's volume has it (as the game's own fog pass finds a pixel's place there).
  const float3 p = (float3(cell) + Within(cell)) * size + pre;
  const float4 clip = p.x * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP] +
                      p.y * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 1] +
                      p.z * ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 2] +
                      ViewRows[FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP + 3];
  const float3 grid = ViewRows[FF7RT_ROW_MIST_GRID].xyz, depths = ViewRows[FF7RT_ROW_MIST_DEPTHS].xyz;
  const float slice = log2(max(clip.w * depths.x + depths.y, 1e-6)) * depths.z;
  const bool seen = clip.w > 0 && all(abs(clip.xy) <= clip.w) && slice <= grid.z - 1;
  if (!seen) {
    if (known && (flags & kMistAfresh) != 0) Grid.Store2(at, 0);
    return;
  }
  const float2 ndc = clip.xy / clip.w;
  const float3 uvw =
      clamp(float3(ndc * float2(0.5, -0.5) + 0.5, (max(slice, 0) + 0.5) / grid.z) * ViewRows[FF7RT_ROW_MIST_SCALE].xyz,
            ViewRows[FF7RT_ROW_MIST_LEAST].xyz, ViewRows[FF7RT_ROW_MIST_MOST].xyz);
  const float4 b = LightScatteringB.SampleLevel(Clamp, uvw, 0);
  float3 light = LightScatteringA.SampleLevel(Clamp, uvw, 0).rgb * (100 / ViewRows[FF7RT_ROW_PRE_EXPOSURE].y);
  float takes = 100 * (b.a + dot(b.rgb, 1.0 / 3));
  if (!all(isfinite(float4(light, takes)))) return;
  if (known && (flags & kMistAtOnce) == 0) {
    light = lerp(UnpackLight(before.x), light, kNewPart);
    takes = lerp(f16tof32(before.y & 0xFFFFu), takes, kNewPart);
  }
  Grid.Store2(at, uint2(PackLight(light), f32tof16(takes) | tag << 16));
}
