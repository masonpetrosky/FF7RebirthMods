// The game's shadow map of the whole level round the camera (sun_map.h, sun_map.hlsli), copied from the buffers its
// own projection of it has bound (sun_map.hlsl).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <vector>

#include "common/dxc.hpp"
#include "direct/sun_map.h"

namespace ff7rt::sun_map {

// What the game's pass over the scene (MainStaticShadowPS) binds of the map: its four buffers, in sun_map.hlsl's order
// of registers, and its constants.
constexpr uint32_t kBuffers = 4;
struct Bindings {
  ff7r::Binding buffers[kBuffers];
  ff7r::Binding globals;
  bool known = false;
};
// They, as the shader `code` declares them. False, with why, when one is missing or is not what sun_map.hlsl reads.
bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Bindings* out, std::string* why);

// Where its $Globals have what takes a pixel to the map (float4x4: a row vector of the pixel's place in the view times
// its depth, to tiles and to cm along the light) and the tiles there are (int4). (A tile's size in texels is a number
// in its code; the constant named for it, StaticShadowDepthTileSize, is 0 in every frame looked at.)
constexpr uint32_t kToShadowAt = 464, kTileRangeAt = 640, kGlobalsBytes = 656;
// And, for a cascade's pass, how deep in the view (cm) it begins to give way to what lies behind it, and one over the
// way until it has.
constexpr uint32_t kFadeFromAt = 564, kFadeByAt = 568;

// The map as the game's pass has it: what takes a place of the world (cm) to its texels, x and y, and along the light
// (cm), and the tiles there are.
struct Light {
  double to_map[3][4] = {};
  int32_t range[4] = {};
};
// Out of the pass's $Globals and of its View (as far as View_PreViewTranslation). False when they make no map: no
// tiles, a texel not of 40 cm, numbers that are none.
bool FromGame(const uint8_t globals[kGlobalsBytes], const uint8_t* view, Light* out);
// Whether two are one map under one light, as far as can be told a kilometre round `place` (the game makes its matrices
// anew each frame, and they come out a little different each time).
bool Same(const Light& a, const Light& b, const float place[3]);

// A part of a level to be filled, in blocks (sun_map.h).
struct Part {
  uint32_t level;
  int32_t x, y;
  uint32_t wide, high;
};

// What there is to fill each frame: whatever has come within a level's reach as the camera moved, and some rows of
// blocks afresh, all of them every kTurns frames (the game brings its tiles into memory as it goes); all of it when the
// map is another.
class Follower {
 public:
  static constexpr uint32_t kRowsAFrame = 2, kTurns = kSunMapBlocks / kRowsAFrame;
  // This frame's parts, none when the camera is at no place. `light` the map now, `camera` in the world (cm).
  const std::vector<Part>& Move(const Light& light, const float camera[3]);
  void Forget() { known_ = false; }              // as at the start
  const Light& light() const { return light_; }  // the header's: the first one seen of this map, held
  const int32_t* camera_block() const { return camera_; }
  uint64_t begun() const { return begun_; }  // how often it was filled whole

 private:
  Light light_;
  bool known_ = false;
  int32_t camera_[2] = {};  // the finest level's block it was in
  uint32_t turn_ = 0;
  uint64_t begun_ = 0;
  std::vector<Part> parts_;
};

struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE buffers[kBuffers]{};  // the game's, in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS map = 0;                // the sky's buffer (gi.hpp), a UAV
  float fade_from = 3650, fade_by = 1.0f / 1350;  // how far from the camera (cm) the map begins to count, and 1 / over
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

void Record(ID3D12GraphicsCommandList* list, const Inputs& in, const Follower& follower,
            const std::vector<Part>& parts);

}  // namespace ff7rt::sun_map
