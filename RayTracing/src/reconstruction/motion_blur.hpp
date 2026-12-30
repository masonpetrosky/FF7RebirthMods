// The game's motion blur, drawn after DLSS Ray Reconstruction instead of before it (motion_blur.hlsl).
//
// Why (2026-12-29, "noise on Cloud"): the game blurs what moves before its upscaler. Our traced light is one sample's
// noise a pixel; the blur draws it out into streaks, and Ray Reconstruction keeps those as the picture. Its guide for
// blurs (blur_guide.hpp) takes most of the grain away, not the streaks on what turns fast. NVIDIA's DLSS-RR
// Integration Guide (3.1) wants such effects after it, as Unreal does with its own upscaler. So Ray Reconstruction is
// given the colour as it was before the blur, and the same blur is made of its picture, at the size of the screen.
//
// The game still makes its own: its output is what its own DLSS takes, on a frame without Ray Reconstruction.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "common/gpu_markers.hpp"

namespace ff7rt::motion_blur {

// Made on the game's device: what Keep records with. (The rest comes with the first list it is given: that one is
// ReShade's, with ReShade's device.)
bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();

// Whether Sharp was called for the last picture (`present`: the count of presents now): the blur is wanted after Ray
// Reconstruction.
bool Asked(uint64_t present);

// Whether the game's motion blur draw about to be made should be kept: it is asked for, and this is the first of the
// two draws of this picture.
bool Wanted(uint64_t present);

// Where its constants ($Globals) hold MotionBlurContext, the only one of them that is read (motion_blur.hlsl).
constexpr uint32_t kContextAt = 352;

// What the draw reads: descriptors in the heap bound on the list, readable by a compute shader, and the address of its
// constants.
struct Inputs {
  D3D12_GPU_DESCRIPTOR_HANDLE color = {}, velocity_flat = {}, velocity_tile = {};
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0;
};

// Records the copy. The list's compute root signature and pipeline are others after it. False, with why, where nothing
// was recorded.
bool Keep(ID3D12GraphicsCommandList* list, const Inputs& in, uint64_t present, std::string* why);

// At each of the blur's draws: the texture it draws into. The last one of a picture is the upscaler's input, which is
// how Sharp knows that input for this blur's.
void DrawnInto(ID3D12Resource* target);

// Before Ray Reconstruction: the colour before the motion blur in place of `blurred`, the upscaler's input:
// R16G16B16A16_FLOAT, of its size, in NON_PIXEL_SHADER_RESOURCE. Null where that input is not the kept blur's (no
// motion blur this frame, as at a camera cut); *why then says so. The list's heap and compute state are others after
// it. Asking is what keeps the next picture's.
ID3D12Resource* Sharp(ID3D12GraphicsCommandList* list, ID3D12Resource* blurred, uint64_t present, std::string* why,
                      ff7r::gpu::TextureAccess access = ff7r::gpu::TextureAccess::kTest);

// After Ray Reconstruction, where Sharp gave this picture's colour: the blur of `picture`, in place (the whole of a
// texture of width x height, in UNORDERED_ACCESS before and after). False, with why, where nothing was recorded. The
// list's heap and compute state are others after it.
bool Blur(ID3D12GraphicsCommandList* list, ID3D12Resource* picture, uint32_t width, uint32_t height, std::string* why);

}  // namespace ff7rt::motion_blur
