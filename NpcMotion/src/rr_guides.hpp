// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include "common/gpu_completion.hpp"
#include "ray_reconstruction.hpp"

namespace npcmotion::rr::guides {

// The evaluator holds its lock across recording, texture use by NGX and the optional debug view.
struct Inputs {
  Microsoft::WRL::ComPtr<ID3D12Resource> gbuffer[3];
  DXGI_FORMAT formats[3];
  uint64_t generation;
  uint32_t retire_at;
  bool first_frame;
  void (*log)(int, const std::string&);
};

bool ValidateInputs(const Inputs& inputs, uint32_t width, uint32_t height, std::string* why);
bool RunGuides(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t color_width, uint32_t color_height,
               uint32_t width, uint32_t height, const Matrices& m, const Inputs& inputs, uint32_t* set,
               std::string* why);
void ShowGuide(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t set, uint32_t width, uint32_t height,
               int guide, ID3D12Resource* color, ID3D12Resource* before, ID3D12Resource* change);
ID3D12Resource* Texture(unsigned index);
void ReleaseRetired(const ff7r::gpu::Completion& progress, bool all);
void Shutdown();

}  // namespace npcmotion::rr::guides
