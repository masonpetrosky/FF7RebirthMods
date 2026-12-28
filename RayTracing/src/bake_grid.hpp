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

// How many times the bake's own level all the daylight from one side may be in a place shut off from the day.
constexpr float kDayMore = 2.0f;
// How many times it is raised at the most on a surface there that is shown, and up to how many times that level, the
// room's other light counted with it (bake_light.hlsli). Of what comes to the probes round a floor its boards get some
// five sixths, the rest is lost on what stands on it. (Kalm's inn, 2026-12-28: at 1.2 the floor by its windows has 0.85
// to 1.05 times the game's light, the picture 1.27 and Cloud's skin 1.38; at 1.35 he is over docs/look.md's 1.5.)
constexpr float kDayRaise = 6.0f, kDayUpTo = 1.2f;
// The share of the light in the open at and under which a place is shut off from the day; from ten times it on it is
// open.
constexpr float kDayShut = 1e-2f;
// The least light a room has, as a share of the artists': what its own falls short of that is theirs (fill_light.hlsli;
// docs/look.md, rule 1). At half the ship's hall reads as one lit by its own chandeliers and Cloud in it is seen; at
// three quarters it is the artists' even light again (2026-12-27).
constexpr float kFill = 0.5f;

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
