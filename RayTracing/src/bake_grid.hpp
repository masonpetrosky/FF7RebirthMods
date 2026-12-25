// The game's own bake round the camera as a grid our rays can ask (bake_grid.h, bake_light.hlsli), filled at its
// SampleGI from the buffers it has bound there (bake_grid.hlsl).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "bake_grid.h"
#include "common/dxc.hpp"

namespace ff7rt::bake_grid {

// How many times the bake's own level all the daylight from one side may be in a place shut off from the day, and how
// much of it it is at the least where any comes in (bake_light.hlsli).
constexpr float kDayMore = 2.0f, kDayLess = 1.0f;
// The share of the light in the open at and under which a place is shut off from the day; from ten times it on it is
// open.
constexpr float kDayShut = 1e-2f;
// How much of the bounced light that is shown is the artists' own (fill_light.hlsli).
constexpr float kFill = 1.0f / 3;

// Which of the game's shaders has the bakes bound: SampleGI, or the composite, with the pictures of the surroundings
// in the place of the probes' light (bake_grid.hlsl, SHOWN).
enum class Reader : uint32_t { kSampleGi, kComposite };

// A reader's bindings that hold the bakes: its eight unbounded tables, in bake_grid.hlsl's order of registers, and the
// constant buffers that say how many environments there are ($Globals) and where they stand (PLESceneInfo).
constexpr uint32_t kTables = 8;
struct Bindings {
  ff7r::Binding tables[kTables];
  ff7r::Binding globals, scene_info;
  bool known = false;
};
// They, as the shader `code` declares them. False, with why, when one is missing or is not what bake_grid.hlsl reads
// (a structure of another size, a constant at another place).
bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Reader reader, Bindings* out,
              std::string* why);

// Where the two constant buffers have what tells whether the game's bakes are still the same ones (Signature).
constexpr uint32_t kEnvironmentsAt = 16;  // SampleGI's $Globals: int, how many there are
constexpr uint32_t kCubesAt = 4096;       // PLESceneInfo: int4 an environment, its cubes
constexpr uint32_t kPlacesAt = 12288;     // PLESceneInfo: float4 an environment, where it stands (w's bits -2: gone)
constexpr uint32_t kMostEnvironments = 256;

struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE tables[kTables]{};          // the game's, in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0, scene_info = 0;  // its constant buffers
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;                     // its View
  D3D12_GPU_VIRTUAL_ADDRESS grid = 0;                     // the sky's buffer (gi.hpp), a UAV
  uint32_t frame = 0;                                     // which blocks have their turn: one more each time
  uint32_t flags = 0;                                     // kGridWholeGrid, kGridAfresh
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

void Record(ID3D12GraphicsCommandList* list, const Inputs& in);

// The sky's votes by the light that the game shows (bake_grid.hlsl, Vote; gi.hpp, RecordVotes): the composite's bakes
// with the votes' buffer for `grid`, its scene depth and G-buffers, and how many records there are across and down.
struct VoteInputs {
  Inputs bakes;
  D3D12_GPU_DESCRIPTOR_HANDLE depth{}, gbuffer_a{}, gbuffer_b{}, gbuffer_d{};
  uint32_t across = 0, down = 0;
};
void RecordVotes(ID3D12GraphicsCommandList* list, const VoteInputs& in);

// The root signature of the passes, for the tests' own forms of them (bake_grid.hlsl, Exact and ShownExact): its
// parameters are the eight tables, $Globals, the View, PLESceneInfo, the constants and the output.
enum Param : UINT {
  kParamGlobals = kTables,
  kParamView,
  kParamSceneInfo,
  kParamConstants,
  kParamOut,
  kParams,
};
constexpr uint32_t kConstants = 3;
ID3D12RootSignature* MakeRoot(ID3D12Device* device, Reader reader, const D3D12_ROOT_PARAMETER1* extra, UINT extra_count,
                              std::string* error);
void Bind(ID3D12GraphicsCommandList* list, const Inputs& in);

}  // namespace ff7rt::bake_grid
