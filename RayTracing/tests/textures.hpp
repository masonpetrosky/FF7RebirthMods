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

// A one-mip BC4 texture from tightly packed rows of 8-byte blocks (tools/export_draw_masks.py), ready to read.
inline ID3D12Resource* Bc4Texture(Gpu& gpu, const std::vector<uint8_t>& blocks, uint32_t width, uint32_t height) {
  if (width == 0 || height == 0) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_BC4_UNORM;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  UINT rows = 0;
  UINT64 row_bytes = 0, total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &row_bytes, &total);
  std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
  const size_t packed = static_cast<size_t>(row_bytes);
  for (UINT r = 0; r < rows && (r + 1) * packed <= blocks.size(); ++r)
    memcpy(staging.data() + size_t{r} * footprint.Footprint.RowPitch, blocks.data() + r * packed, packed);
  ID3D12Resource* upload = gpu.Upload(staging);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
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

// BC4's red at texel (x, y) of tightly packed blocks, by the format's specification (the GPU's decode may differ by a
// few 255ths near the middle: docs/recon.md).
inline float Bc4Texel(const std::vector<uint8_t>& blocks, uint32_t width, uint32_t x, uint32_t y) {
  const uint32_t blocks_across = (width + 3) / 4;
  const size_t at = (size_t{y / 4} * blocks_across + x / 4) * 8;
  if (at + 8 > blocks.size()) return 0;
  const float r0 = blocks[at], r1 = blocks[at + 1];
  uint64_t bits = 0;
  for (int i = 0; i < 6; ++i) bits |= uint64_t{blocks[at + 2 + i]} << (8 * i);
  const uint32_t code = static_cast<uint32_t>(bits >> (3 * ((y % 4) * 4 + x % 4))) & 7;
  float value = 0;
  if (r0 > r1) {
    value = code == 0 ? r0 : code == 1 ? r1 : ((8 - code) * r0 + (code - 1) * r1) / 7;
  } else {
    value = code == 0 ? r0 : code == 1 ? r1 : code == 6 ? 0 : code == 7 ? 255 : ((6 - code) * r0 + (code - 1) * r1) / 5;
  }
  return value / 255;
}

}  // namespace ff7rt::test
