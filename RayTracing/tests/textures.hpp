// Textures for the offline tests: masks as tools/rdc_textures.py saves them.
// SPDX-License-Identifier: MIT

#pragma once

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gpu.hpp"

namespace ff7rt::test {

// A BC4 texture with every mip tools/rdc_textures.py saved (tightly packed rows of 8-byte blocks), ready to read.
inline ID3D12Resource* MaskTexture(Gpu& gpu, const std::filesystem::path& dir, uint32_t rid) {
  std::ifstream info_file(dir / ("tex" + std::to_string(rid) + ".json"));
  std::string text((std::istreambuf_iterator<char>(info_file)), std::istreambuf_iterator<char>());
  const auto number = [&](const char* key) {
    const size_t at = text.find(std::string("\"") + key + "\"");
    return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(text.substr(text.find(':', at) + 1)));
  };
  const uint32_t width = number("width"), height = number("height"), mips = number("mips");
  if (width == 0 || height == 0 || mips == 0) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = static_cast<UINT16>(mips);
  desc.Format = DXGI_FORMAT_BC4_UNORM;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(mips);
  std::vector<UINT> rows(mips);
  std::vector<UINT64> row_bytes(mips);
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, mips, 0, footprints.data(), rows.data(), row_bytes.data(), &total);
  std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
  for (uint32_t m = 0; m < mips; ++m) {
    const std::vector<uint8_t> data = ff7rt::test::ReadFile(dir / ("tex" + std::to_string(rid) + "_mip" +
                                                                   std::to_string(m) + ".bin"));
    const size_t packed = static_cast<size_t>(row_bytes[m]);
    for (UINT r = 0; r < rows[m] && (r + 1) * packed <= data.size(); ++r)
      memcpy(staging.data() + footprints[m].Offset + size_t{r} * footprints[m].Footprint.RowPitch,
             data.data() + r * packed, packed);
  }
  ID3D12Resource* upload = gpu.Upload(staging);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    for (uint32_t m = 0; m < mips; ++m) {
      D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
      dst.SubresourceIndex = m;
      D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
      src.PlacedFootprint = footprints[m];
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = texture;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1, &b);
  });
  upload->Release();
  return texture;
}


}  // namespace ff7rt::test
