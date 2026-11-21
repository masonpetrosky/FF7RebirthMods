// Stage 5's passes (docs/plan.md, stage 5): at SampleGI's dispatch, right after the game's, writing its
// EnvironmentIrradianceB through the game's own UAV descriptor, for the patched composite (composite_patch.hpp) to
// take as the diffuse irradiance where its alpha is our marker. No resource of ours is needed for B: the add-on cannot
// tell which resource a descriptor table's slot views, and B is still in SampleGI's UAV state there.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::gi {

// What our pass writes into B.
enum class Mode : uint32_t {
  kOff = 0,     // nothing: the composite (patched or not) as the game's
  kMarker = 1,  // B as SampleGI wrote it, marked: the bake without the composite's AO and steering (step 1's check)
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Our pass for `mode` over the pixels SampleGI's dispatch covers (its groups times its thread group size, from 0, 0;
// our groups are 8 x 8 and stop at B's size), `b` the GPU handle of the game's UAV descriptor of B in the bound
// descriptor heap. The caller orders it after the game's dispatch (a UAV barrier) and puts the game's compute state
// back after it.
void Record(ID3D12GraphicsCommandList* list, Mode mode, D3D12_GPU_DESCRIPTOR_HANDLE b, uint32_t width,
            uint32_t height);

}  // namespace ff7rt::gi
