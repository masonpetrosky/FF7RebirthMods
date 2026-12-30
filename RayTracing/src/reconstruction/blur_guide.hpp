// DLSS Ray Reconstruction's guide for what the game blurs before it (blur_guide.hlsl; NVIDIA's DLSS-RR Integration
// Guide, 3.4.13, "Depth of Field Guide": also for other blurs that move nothing).
//
// Why (2026-12-29, "noise on Cloud"): the game blurs its picture before the upscaler. A cutscene's depth of field comes
// first, then the motion blur, whose R11G11B10_FLOAT output is what the upscaler is given (at a cut, with nothing to
// blur by, the scene colour itself). Our traced light is one sample's noise a pixel. Drawn out by those blurs it
// reaches Ray Reconstruction as streaks a few pixels long, which it takes for the picture and keeps: fine grain on
// whatever moves, on dim cloth and hair most. (Skin has its own guide, sss_guide.hpp.) This guide says how much the
// blurs changed each pixel, so that Ray Reconstruction knows the noise from the picture.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "common/gpu_markers.hpp"

namespace ff7rt::blur_guide {

// Made on the game's device: what Keep records with. (Make's own come with the first list it is given: that one is
// ReShade's, with ReShade's device.)
bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Whether the colour that a blur of the game's is about to read should be kept: Make was called for the last picture
// (`present`: the count of presents now), and none is kept for this one yet, so that the first blur of a picture has
// it.
bool Wanted(uint64_t present);

// Records the copy of `sharp`, a descriptor in the heap bound on `list`, readable by a compute shader. The list's
// compute root signature and pipeline are others after it. False, with why, where its buffer could not be made.
bool Keep(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE sharp, uint64_t present, std::string* why);

// Records the guide of `blurred`, the upscaler's input (readable by a compute shader), against the colour kept for this
// picture: an R16_FLOAT texture of its size, in NON_PIXEL_SHADER_RESOURCE as DLSS reads its inputs. Null where none
// was kept (no blur this frame) or it was of another size; *why then says so. The list's heap and compute state are
// others after it. Asking is what keeps the next picture's colour.
ID3D12Resource* Make(ID3D12GraphicsCommandList* list, ID3D12Resource* blurred, uint64_t present, std::string* why,
                     ff7r::gpu::TextureAccess access = ff7r::gpu::TextureAccess::kTest);

}  // namespace ff7rt::blur_guide
