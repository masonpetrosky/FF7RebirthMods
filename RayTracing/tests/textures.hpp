// Textures for the offline tests: one upload for every kind (the scene depth, raw G-buffers, masks as
// tools/rdc_textures.py saves them), each kind a thin wrapper that only lays out its data.
// SPDX-License-Identifier: MIT

#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"

namespace ff7rt::test {

// A texture of `format` with one mip per entry of `mips`, each its tightly packed rows (of pixels, or of 4x4 blocks for
// a block format; rows past the data's end left zero), in NON_PIXEL_SHADER_RESOURCE, ready to read; null when it
// cannot be made.
inline ID3D12Resource* UploadTexture(Gpu& gpu, DXGI_FORMAT format, uint32_t width, uint32_t height,
                                     const std::vector<std::vector<uint8_t>>& mips) {
  if (width == 0 || height == 0 || mips.empty()) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = static_cast<UINT16>(mips.size());
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  const UINT count = static_cast<UINT>(mips.size());
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(count);
  std::vector<UINT> rows(count);
  std::vector<UINT64> row_bytes(count);
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, count, 0, footprints.data(), rows.data(), row_bytes.data(), &total);
  std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
  for (UINT m = 0; m < count; ++m) {
    const size_t packed = static_cast<size_t>(row_bytes[m]);
    for (UINT r = 0; r < rows[m] && (r + 1) * packed <= mips[m].size(); ++r)
      memcpy(staging.data() + footprints[m].Offset + size_t{r} * footprints[m].Footprint.RowPitch,
             mips[m].data() + r * packed, packed);
  }
  ID3D12Resource* upload = gpu.Upload(staging);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    for (UINT m = 0; m < count; ++m) {
      D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
      dst.SubresourceIndex = m;
      D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
      src.PlacedFootprint = footprints[m];
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  });
  upload->Release();
  return texture;
}

// The unsigned number after "key": in a small JSON file's text (tools/rdc_textures.py's, the depth dump's); 0 when
// there is none.
inline uint32_t JsonNumber(const std::string& json, const char* key) {
  const size_t at = json.find(std::string("\"") + key + "\"");
  return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(json.substr(json.find(':', at) + 1)));
}

// A one-mip texture of a format of 4 bytes a pixel from tightly packed rows (tools/rdc_textures.py's mip 0); null
// when the data is short.
inline ID3D12Resource* PixelTexture(Gpu& gpu, const std::vector<uint8_t>& raw, uint32_t width, uint32_t height,
                                    DXGI_FORMAT format) {
  if (raw.size() < size_t{width} * height * 4) return nullptr;
  return UploadTexture(gpu, format, width, height, {raw});
}

// The saved D32S8 depth (8 bytes a pixel: float depth, stencil, padding) as an R32_FLOAT texture in
// NON_PIXEL_SHADER_RESOURCE state, the depth plane's state at the base pass.
inline ID3D12Resource* DepthTexture(Gpu& gpu, const std::filesystem::path& folder, uint32_t* width,
                                    uint32_t* height) {
  const std::vector<uint8_t> info = ReadFile(folder / "depth_11450.json");
  const std::string json(info.begin(), info.end());
  *width = JsonNumber(json, "width");
  *height = JsonNumber(json, "height");
  const std::vector<uint8_t> raw = ReadFile(folder / "depth_11450.bin");
  if (*width == 0 || raw.size() < size_t{*width} * *height * 8) return nullptr;
  std::vector<uint8_t> depth(size_t{*width} * *height * 4);
  for (size_t i = 0; i < size_t{*width} * *height; ++i) memcpy(depth.data() + i * 4, raw.data() + i * 8, 4);
  return UploadTexture(gpu, DXGI_FORMAT_R32_FLOAT, *width, *height, {depth});
}

// A BC4 texture with every mip tools/rdc_textures.py saved (tightly packed rows of 8-byte blocks), ready to read.
inline ID3D12Resource* MaskTexture(Gpu& gpu, const std::filesystem::path& dir, uint32_t rid) {
  const std::vector<uint8_t> info = ReadFile(dir / ("tex" + std::to_string(rid) + ".json"));
  const std::string json(info.begin(), info.end());
  const uint32_t width = JsonNumber(json, "width"), height = JsonNumber(json, "height"),
                 mip_count = JsonNumber(json, "mips");
  if (width == 0 || height == 0 || mip_count == 0) return nullptr;
  std::vector<std::vector<uint8_t>> mips;
  for (uint32_t m = 0; m < mip_count; ++m)
    mips.push_back(ReadFile(dir / ("tex" + std::to_string(rid) + "_mip" + std::to_string(m) + ".bin")));
  return UploadTexture(gpu, DXGI_FORMAT_BC4_UNORM, width, height, mips);
}

// A one-mip BC4 texture from tightly packed rows of 8-byte blocks (tools/export_draw_masks.py), ready to read.
inline ID3D12Resource* Bc4Texture(Gpu& gpu, const std::vector<uint8_t>& blocks, uint32_t width, uint32_t height) {
  return UploadTexture(gpu, DXGI_FORMAT_BC4_UNORM, width, height, {blocks});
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
