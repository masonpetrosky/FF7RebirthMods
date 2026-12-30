// The mean of the sky that the picture shows, for the light of a sky without a sun (sky.hpp): read off the finished
// colour and the scene's depth just before Ray Reconstruction has them (common/links.hpp, SceneShownFn).
// SPDX-License-Identifier: MIT
#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "atmosphere/sky.hpp"

namespace ff7rt::shown_sky {

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// The view whose picture comes next, by its matrix (row vectors to the screen; null: none), and its sun's way (0:
// none).
void SetView(const float to_clip[16], const float to_sun[3]);

// Records a look at `color` (its light times `pre_exposure`) and `depth` (0 where nothing stands), both readable by a
// compute shader and `width` x `height` from their corner. The list's compute state is another after it.
void Record(ID3D12GraphicsCommandList* list, ID3D12Resource* color, ID3D12Resource* depth, uint32_t width,
            uint32_t height, float pre_exposure);

// The last look that the GPU has finished and that found some sky.
ShownSky Read();

}  // namespace ff7rt::shown_sky
