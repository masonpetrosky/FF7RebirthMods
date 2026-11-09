// The Kalm frame's scene depth for the offline tests' checks.
// SPDX-License-Identifier: MIT

#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gpu.hpp"

namespace ff7rt::test {

// The saved D32S8 depth (8 bytes a pixel: float depth, stencil, padding) as an R32_FLOAT texture in
// NON_PIXEL_SHADER_RESOURCE state, the depth plane's state at the base pass.
inline ID3D12Resource* DepthTexture(Gpu& gpu, const std::filesystem::path& folder, uint32_t* width,
                             uint32_t* height) {
  std::ifstream info(folder / "depth_11450.json");
  std::string json((std::istreambuf_iterator<char>(info)), std::istreambuf_iterator<char>());
  const auto number = [&](const char* key) {
    const size_t at = json.find(key);
    return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(json.substr(json.find(':', at) + 1)));
  };
  *width = number("\"width\"");
  *height = number("\"height\"");
  const std::vector<uint8_t> raw = ReadFile(folder / "depth_11450.bin");
  if (*width == 0 || raw.size() < size_t{*width} * *height * 8) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = *width;
  desc.Height = *height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R32_FLOAT;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
  std::vector<uint8_t> pixels(static_cast<size_t>(total));
  for (uint32_t y = 0; y < *height; ++y)
    for (uint32_t x = 0; x < *width; ++x)
      memcpy(pixels.data() + size_t{y} * footprint.Footprint.RowPitch + size_t{x} * 4,
             raw.data() + (size_t{y} * *width + x) * 8, 4);
  ID3D12Resource* upload = gpu.Upload(pixels);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    dst.SubresourceIndex = 0;
    D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = texture;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &barrier);
  });
  upload->Release();
  return texture;
}

}  // namespace ff7rt::test
