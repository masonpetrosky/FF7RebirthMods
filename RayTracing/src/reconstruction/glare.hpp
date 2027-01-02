// The game's first glare draw uses its own low-resolution history. Feed the same glare chain from the picture
// Ray Reconstruction actually shows, after motion blur. Neither history is changed.
// SPDX-License-Identifier: MIT
#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::glare {

// Byte offsets in GlareExpansionPS, reflected at pipeline creation.
inline constexpr uint32_t kSourceMin = 464, kSourceSize = 480, kDestinationMin = 688, kDestinationInverse = 712,
                          kScale = 784;

// At a successful evaluation. The whole picture is in UNORDERED_ACCESS on entry and on return. Only do work
// where a matching expansion has just been seen. As with motion blur the caller is done with the list's bindings.
void Prepare(ID3D12GraphicsCommandList* list, ID3D12Resource* picture, uint32_t width, uint32_t height,
             uint64_t present, std::string* error);

// From the expansion shader's source rectangle, in texels. Keep the floats until checked against the target.
struct SourceSize {
  float width, height;
};

// At a full-target 2:1 or 3:2 expansion. Use this present's result once if the grid and multiplier match.
// False leaves the game's draw in charge. The target is in RENDER_TARGET on entry and return.
bool Expand(ID3D12GraphicsCommandList* list, ID3D12Resource* target, SourceSize source, float scale, uint64_t present);
void Shutdown();

}  // namespace ff7rt::glare
