// The game's mist round the camera as a grid our rays can ask (mist.h, mist.hlsli), filled from the volume its fog pass
// has bound (mist.hlsl).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "atmosphere/mist.h"
#include "common/dxc.hpp"

namespace ff7rt::mist {

// The bindings of the game's pass that adds its mist up along the view: the volume with each point's own, and the View.
struct Bindings {
  ff7r::Binding light, takes, view;
};
// Whether `code` is that pass, by the names it declares.
bool IsMistPass(const void* code, size_t size);
// Its bindings, as the shader declares them. False, with why, when one is not what mist.hlsl reads. (Its View's members
// are the caller's to check: ViewLayoutMatches, kViewMist.)
bool Describe(const ff7r::Dxc& reflection, const void* code, size_t size, Bindings* out, std::string* why);

struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE light{}, takes{};  // the game's, in the bound heap
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;            // the View of the same view and frame
  D3D12_GPU_VIRTUAL_ADDRESS grid = 0;            // the sky's buffer (gi.hpp), a UAV
  uint32_t frame = 0;                            // another point of each cell each time
  uint32_t flags = 0;                            // kMistAtOnce, kMistAfresh
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

void Record(ID3D12GraphicsCommandList* list, const Inputs& in);

}  // namespace ff7rt::mist
