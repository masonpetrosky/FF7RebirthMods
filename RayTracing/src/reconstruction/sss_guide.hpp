// DLSS Ray Reconstruction's screen-space subsurface scattering guide (sss_guide.hlsl; NVIDIA's DLSS-RR Integration
// Guide, 3.4.12), made at the game's subsurface pass's recombine draw.
//
// Why (session 109, "noisy on people's skin, more so on camera cuts"): our traced light is one sample's noise a pixel,
// which Ray Reconstruction takes out. But the game's subsurface pass comes before Ray Reconstruction and blurs skin's
// diffuse light at half resolution: skin's noise reaches Ray Reconstruction as soft blotches a few pixels wide, which
// it cannot tell from the picture without many frames of history (after a camera cut: none). This guide is NVIDIA's
// input for exactly that: how much the pass changed each pixel, so that Ray Reconstruction knows the colour before it.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "common/gpu_markers.hpp"

namespace ff7rt::sss_guide {

// What the pass reads: the recombine draw's own descriptors (in the heap bound on the list) and its render target.
struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE before = {};     // SubsurfaceInput0: the scene colour before the pass
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_b = {};  // the shading model, the metallic
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c = {};  // the base colour (the game's sRGB view)
  ID3D12Resource* after = nullptr;             // the draw's render target: the scene colour after the pass
  D3D12_RESOURCE_STATES after_state = D3D12_RESOURCE_STATE_RENDER_TARGET;  // its state, kept
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Records the guide of the draw just recorded on `list`: the render target's texels copied out (it is left in the
// state it was in), the pass, its rows copied into the guide's texture. Sets the list's compute root signature and
// pipeline (the caller puts the game's back). False, with why, when the render target is not a single-sample 2D
// R16G16B16A16_FLOAT texture or the guide's buffers could not be made: nothing is recorded then.
bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why);

// The guide's texture (R16_FLOAT, the size of the scene colour, at rest in NON_PIXEL_SHADER_RESOURCE as DLSS reads
// its inputs) and the count of the passes recorded into it; null before the first. A texture replaced by one of
// another size stays alive for the frames that may still read it.
ID3D12Resource* Texture(uint64_t* stamp, ff7r::gpu::TextureAccess access = ff7r::gpu::TextureAccess::kTest);

}  // namespace ff7rt::sss_guide
