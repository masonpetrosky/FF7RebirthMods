// Textures for the offline tests: one upload for every kind (the scene depth, raw G-buffers, masks as
// tools/rdc_textures.py saves them), each kind a thin wrapper that only lays out its data.
// SPDX-License-Identifier: MIT

#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::test {

// A texture of `format` with `slices` array slices of `mip_count` mips each; `subresources` slice by slice, mip by mip
// (D3D12's subresource order), each its tightly packed rows (of pixels, or of 4x4 blocks for a block format; rows past
// the data's end left zero), with `flags`, left in `state`; null when it cannot be made.
inline ID3D12Resource* UploadTextureArray(
    Gpu& gpu, DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t slices, uint32_t mip_count,
    const std::vector<std::vector<uint8_t>>& subresources, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
    D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) {
  const UINT count = slices * mip_count;
  if (width == 0 || height == 0 || count == 0 || subresources.size() != count) return nullptr;
  D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = static_cast<UINT16>(slices);
  desc.MipLevels = static_cast<UINT16>(mip_count);
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Flags = flags;
  ID3D12Resource* texture = nullptr;
  if (FAILED(gpu.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 nullptr, IID_PPV_ARGS(&texture))))
    return nullptr;
  // (For GPU-based validation's messages. A caller that knows more gives a better one.)
  static std::atomic<uint32_t> uploaded = 0;
  texture->SetName((L"uploaded texture " + std::to_wstring(uploaded++) + L": " + std::to_wstring(width) + L" x " +
                    std::to_wstring(height) + L", format " + std::to_wstring(format))
                       .c_str());
  std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(count);
  std::vector<UINT> rows(count);
  std::vector<UINT64> row_bytes(count);
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, 0, count, 0, footprints.data(), rows.data(), row_bytes.data(), &total);
  std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
  for (UINT s = 0; s < count; ++s) {
    const size_t packed = static_cast<size_t>(row_bytes[s]);
    for (UINT r = 0; r < rows[s] && (r + 1) * packed <= subresources[s].size(); ++r)
      memcpy(staging.data() + footprints[s].Offset + size_t{r} * footprints[s].Footprint.RowPitch,
             subresources[s].data() + r * packed, packed);
  }
  ID3D12Resource* upload = gpu.Upload(staging);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    for (UINT s = 0; s < count; ++s) {
      D3D12_TEXTURE_COPY_LOCATION dst = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
      dst.SubresourceIndex = s;
      D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
      src.PlacedFootprint = footprints[s];
      list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    if (state != D3D12_RESOURCE_STATE_COPY_DEST)
      compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_DEST, state);
  });
  upload->Release();
  return texture;
}

// A texture of `format` with one mip per entry of `mips`, in NON_PIXEL_SHADER_RESOURCE, ready to read (as above).
inline ID3D12Resource* UploadTexture(Gpu& gpu, DXGI_FORMAT format, uint32_t width, uint32_t height,
                                     const std::vector<std::vector<uint8_t>>& mips) {
  return UploadTextureArray(gpu, format, width, height, 1, static_cast<uint32_t>(mips.size()), mips);
}

// One mip of slice 0 of a 2D texture of `texel_bytes` texels, in `state` before and after, as tightly packed rows.
inline std::vector<uint8_t> ReadTexture(Gpu& gpu, ID3D12Resource* texture, D3D12_RESOURCE_STATES state,
                                        uint32_t texel_bytes, uint32_t mip = 0) {
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  UINT64 total = 0;
  gpu.device->GetCopyableFootprints(&desc, mip, 1, 0, &footprint, nullptr, nullptr, &total);
  ID3D12Resource* back = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(total), D3D12_RESOURCE_FLAG_NONE);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    compute::Transition(list, texture, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION from = {texture, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION to = {back, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    from.SubresourceIndex = mip;
    to.PlacedFootprint = footprint;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE, state);
  });
  const size_t row = static_cast<size_t>(footprint.Footprint.Width) * texel_bytes;
  std::vector<uint8_t> pixels(row * footprint.Footprint.Height, 0);
  uint8_t* mapped = nullptr;
  if (SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
    for (uint32_t y = 0; y < footprint.Footprint.Height; ++y)
      memcpy(pixels.data() + y * row, mapped + size_t{y} * footprint.Footprint.RowPitch, row);
    back->Unmap(0, nullptr);
  }
  back->Release();
  return pixels;
}

// The unsigned number after "key": in a small JSON file's text (tools/rdc_textures.py's, the depth dump's); 0 when
// there is none.
inline uint32_t JsonNumber(const std::string& json, const char* key) {
  const size_t at = json.find(std::string("\"") + key + "\"");
  return at == std::string::npos ? 0u : static_cast<uint32_t>(std::stoul(json.substr(json.find(':', at) + 1)));
}

// The string after "key": in a small JSON file's text; empty when there is none.
inline std::string JsonText(const std::string& json, const char* key) {
  const size_t at = json.find(std::string("\"") + key + "\"");
  if (at == std::string::npos) return "";
  const size_t open = json.find('"', json.find(':', at) + 1), close = json.find('"', open + 1);
  return open == std::string::npos || close == std::string::npos ? "" : json.substr(open + 1, close - open - 1);
}

// The file a draw's dump (tools/rdc_meshdispatch.py with RDC_SAVETEX=1) saved for the texture its shader reads as
// `name` (its state.txt's "SRV <name>" or "SRV SceneTexturesStruct_<name>" line), mip `mip`; empty when it binds none.
inline std::filesystem::path DumpTexture(const std::filesystem::path& folder, const std::string& name,
                                         uint32_t mip = 0) {
  std::ifstream state(folder / "state.txt");
  std::string line;
  while (std::getline(state, line)) {
    if (line.find("SRV " + name + " ") == std::string::npos &&
        line.find("SRV SceneTexturesStruct_" + name + " ") == std::string::npos)
      continue;
    const size_t tex = line.find(" tex");
    if (tex == std::string::npos) continue;
    const std::string id = line.substr(tex + 4, line.find(' ', tex + 4) - (tex + 4));
    return folder / ("tex" + id + "_s0_m" + std::to_string(mip) + ".bin");
  }
  return {};
}

// A one-mip texture of a format of 4 bytes a pixel from tightly packed rows (tools/rdc_textures.py's mip 0); null
// when the data is short.
inline ID3D12Resource* PixelTexture(Gpu& gpu, const std::vector<uint8_t>& raw, uint32_t width, uint32_t height,
                                    DXGI_FORMAT format) {
  if (raw.size() < size_t{width} * height * 4) return nullptr;
  return UploadTexture(gpu, format, width, height, {raw});
}

// The scene depth a depth folder holds, its path without the extension (.json its size, .bin the D32S8 data):
// tools/rdc_depth_state.py's depth_<eid>, Kalm's 11450 where the folder has it (it holds several events), else the
// folder's only one (the market's 16382); empty when there is none to choose.
inline std::filesystem::path SceneDepthStem(const std::filesystem::path& folder) {
  const std::filesystem::path kalm = folder / "depth_11450";
  if (std::filesystem::exists(kalm.string() + ".json")) return kalm;
  std::vector<std::filesystem::path> found;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(folder, ec))
    if (e.path().extension() == ".json" && e.path().stem().string().rfind("depth_", 0) == 0)
      found.push_back(folder / e.path().stem());
  return found.size() == 1 ? found[0] : std::filesystem::path();
}

// The saved D32S8 depth (8 bytes a pixel: float depth, stencil, padding) as an R32_FLOAT texture in
// NON_PIXEL_SHADER_RESOURCE state, the depth plane's state at the base pass (SceneDepthStem's).
inline ID3D12Resource* DepthTexture(Gpu& gpu, const std::filesystem::path& folder, uint32_t* width, uint32_t* height) {
  const std::filesystem::path stem = SceneDepthStem(folder);
  if (stem.empty()) return nullptr;
  const std::vector<uint8_t> info = ReadFile(stem.string() + ".json");
  const std::string json(info.begin(), info.end());
  *width = JsonNumber(json, "width");
  *height = JsonNumber(json, "height");
  const std::vector<uint8_t> raw = ReadFile(stem.string() + ".bin");
  if (*width == 0 || raw.size() < size_t{*width} * *height * 8) return nullptr;
  std::vector<uint8_t> depth(size_t{*width} * *height * 4);
  for (size_t i = 0; i < size_t{*width} * *height; ++i) memcpy(depth.data() + i * 4, raw.data() + i * 8, 4);
  return UploadTexture(gpu, DXGI_FORMAT_R32_FLOAT, *width, *height, {depth});
}

// The format a texture tools/rdc_textures.py saved is viewed with, as the game views it: base colours (BC1 and BGRA8)
// as sRGB, its BC4 masks and metallic and its BC5 normals as UNORM; DXGI_FORMAT_UNKNOWN for another.
inline DXGI_FORMAT GameTextureFormat(const std::string& name) {
  // The uncompressed white material in the street's base pass is bound through an sRGB view.
  if (name == "B8G8R8A8_TYPELESS" || name == "B8G8R8A8_SRGB") return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
  if (name.rfind("BC1", 0) == 0) return DXGI_FORMAT_BC1_UNORM_SRGB;
  if (name.rfind("BC4", 0) == 0) return DXGI_FORMAT_BC4_UNORM;
  if (name.rfind("BC5", 0) == 0) return DXGI_FORMAT_BC5_UNORM;
  return DXGI_FORMAT_UNKNOWN;
}

// A texture with every mip tools/rdc_textures.py saved (tightly packed rows of blocks), in its game's view format
// (GameTextureFormat), ready to read; null when it cannot be made.
inline ID3D12Resource* GameTexture(Gpu& gpu, const std::filesystem::path& dir, uint32_t rid) {
  const std::vector<uint8_t> info = ReadFile(dir / ("tex" + std::to_string(rid) + ".json"));
  const std::string json(info.begin(), info.end());
  const uint32_t width = JsonNumber(json, "width"), height = JsonNumber(json, "height"),
                 mip_count = JsonNumber(json, "mips");
  const DXGI_FORMAT format = GameTextureFormat(JsonText(json, "format"));
  if (width == 0 || height == 0 || mip_count == 0 || format == DXGI_FORMAT_UNKNOWN) return nullptr;
  std::vector<std::vector<uint8_t>> mips;
  for (uint32_t m = 0; m < mip_count; ++m)
    mips.push_back(ReadFile(dir / ("tex" + std::to_string(rid) + "_mip" + std::to_string(m) + ".bin")));
  return UploadTexture(gpu, format, width, height, mips);
}

// A one-mip BC4 texture from tightly packed rows of 8-byte blocks (tools/export_draw_masks.py), ready to read.
inline ID3D12Resource* Bc4Texture(Gpu& gpu, const std::vector<uint8_t>& blocks, uint32_t width, uint32_t height) {
  return UploadTexture(gpu, DXGI_FORMAT_BC4_UNORM, width, height, {blocks});
}

enum class Bc4Decoder { kSpecification, kNvidia };

// BC4's red at texel (x, y) of tightly packed blocks, by the format's specification (the GPU's decode may differ by a
// few 255ths near the middle: docs/recon.md).
inline float Bc4Texel(const std::vector<uint8_t>& blocks, uint32_t width, uint32_t x, uint32_t y,
                      Bc4Decoder decoder = Bc4Decoder::kSpecification) {
  const uint32_t blocks_across = (width + 3) / 4;
  const size_t at = (size_t{y / 4} * blocks_across + x / 4) * 8;
  if (at + 8 > blocks.size()) return 0;
  const float r0 = blocks[at], r1 = blocks[at + 1];
  uint64_t bits = 0;
  for (int i = 0; i < 6; ++i) bits |= uint64_t{blocks[at + 2 + i]} << (8 * i);
  const uint32_t code = static_cast<uint32_t>(bits >> (3 * ((y % 4) * 4 + x % 4))) & 7;
  if (decoder == Bc4Decoder::kNvidia) {
    // Measured on the 5070 Ti with both endpoint orders and all codes.
    // The 16-bit UNORM result is linear in the original bytes (docs/recon.md).
    constexpr uint16_t eight[] = {0, 257, 36, 72, 113, 144, 185, 221};
    constexpr uint16_t six[] = {0, 257, 48, 96, 161, 209};
    if (r0 <= r1 && code >= 6) return code == 6 ? 0.0f : 1.0f;
    const float weight = r0 > r1 ? eight[code] : six[code];
    return (r0 * (257 - weight) + r1 * weight) / 65535;
  }
  float value = 0;
  if (r0 > r1) {
    value = code == 0 ? r0 : code == 1 ? r1 : ((8 - code) * r0 + (code - 1) * r1) / 7;
  } else {
    value = code == 0 ? r0 : code == 1 ? r1 : code == 6 ? 0 : code == 7 ? 255 : ((6 - code) * r0 + (code - 1) * r1) / 5;
  }
  return value / 255;
}

// How a BC1 texel is decoded: by the format's specification (exact thirds and halves of the endpoints expanded to
// 0-255), or as NVIDIA's GPUs decode it (integer interpolation of the 5-bit channels and of the 6-bit green expanded
// to 8 bits, rounding their own way: up to 5 of 255 off the specification in green, the formulas of rgbcx's NVIDIA
// mode; this test's GPU gave exactly these on 2026-11-21).
enum class Bc1Decoder { kSpecification, kNvidia };

// BC1's colour at texel (x, y) of tightly packed blocks, decoded by `decoder`: the stored values (an sRGB texture's
// are sRGB-encoded), 0-255 a channel; a three-colour block's fourth code black.
inline void Bc1Texel(const std::vector<uint8_t>& blocks, uint32_t width, uint32_t x, uint32_t y, float rgb[3],
                     Bc1Decoder decoder = Bc1Decoder::kSpecification) {
  const uint32_t blocks_across = (width + 3) / 4;
  const size_t at = (size_t{y / 4} * blocks_across + x / 4) * 8;
  rgb[0] = rgb[1] = rgb[2] = 0;
  if (at + 8 > blocks.size()) return;
  const uint32_t c0 = blocks[at] | blocks[at + 1] << 8, c1 = blocks[at + 2] | blocks[at + 3] << 8;
  uint32_t bits = 0;
  memcpy(&bits, &blocks[at + 4], 4);
  const uint32_t code = (bits >> (2 * ((y % 4) * 4 + x % 4))) & 3;
  if (decoder == Bc1Decoder::kNvidia) {
    const int r0 = (c0 >> 11) & 31, g0 = (c0 >> 5) & 63, b0 = c0 & 31;
    const int r1 = (c1 >> 11) & 31, g1 = (c1 >> 5) & 63, b1 = c1 & 31;
    const int ge0 = g0 << 2 | g0 >> 4, ge1 = g1 << 2 | g1 >> 4;                 // green expanded to 8 bits
    const auto third5 = [](int v0, int v1) { return (2 * v0 + v1) * 22 / 8; };  // 2/3 v0 + 1/3 v1
    const auto third6 = [](int e0, int e1) { return (256 * e0 + (e1 - e0) / 4 + 128 + (e1 - e0) * 80) / 256; };
    const auto half5 = [](int v0, int v1) { return (v0 + v1) * 33 / 8; };
    const auto half6 = [](int e0, int e1) { return (256 * e0 + (e1 - e0) / 4 + 128 + (e1 - e0) * 128) / 256; };
    int out[3] = {};
    if (code == 0) {
      out[0] = r0 << 3 | r0 >> 2, out[1] = ge0, out[2] = b0 << 3 | b0 >> 2;
    } else if (code == 1) {
      out[0] = r1 << 3 | r1 >> 2, out[1] = ge1, out[2] = b1 << 3 | b1 >> 2;
    } else if (c0 > c1) {
      if (code == 2) out[0] = third5(r0, r1), out[1] = third6(ge0, ge1), out[2] = third5(b0, b1);
      if (code == 3) out[0] = third5(r1, r0), out[1] = third6(ge1, ge0), out[2] = third5(b1, b0);
    } else if (code == 2) {
      out[0] = half5(r0, r1), out[1] = half6(ge0, ge1), out[2] = half5(b0, b1);
    }
    for (int k = 0; k < 3; ++k) rgb[k] = static_cast<float>(out[k]);
    return;
  }
  const auto expand = [](uint32_t c, float out[3]) {
    out[0] = ((c >> 11) & 31) * 255.0f / 31;
    out[1] = ((c >> 5) & 63) * 255.0f / 63;
    out[2] = (c & 31) * 255.0f / 31;
  };
  float a[3], b[3];
  expand(c0, a);
  expand(c1, b);
  for (int k = 0; k < 3; ++k) {
    if (code == 0) rgb[k] = a[k];
    if (code == 1) rgb[k] = b[k];
    if (c0 > c1) {
      if (code == 2) rgb[k] = (2 * a[k] + b[k]) / 3;
      if (code == 3) rgb[k] = (a[k] + 2 * b[k]) / 3;
    } else if (code == 2) {
      rgb[k] = (a[k] + b[k]) / 2;
    }
  }
}

// Half floats (R16G16B16A16_FLOAT texels on the CPU).
inline float HalfToFloat(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
  float value;
  if (exponent == 0) value = std::ldexp(static_cast<float>(mantissa), -24);
  else if (exponent == 31) value = mantissa == 0 ? INFINITY : NAN;
  else value = std::ldexp(static_cast<float>(mantissa | 1024), static_cast<int>(exponent) - 25);
  return sign != 0 ? -value : value;
}

// A float as a half, rounded to the nearest, ties to even (below the normal range: zero; past it: infinity).
inline uint16_t FloatToHalf(float value) {
  uint32_t bits = 0;
  memcpy(&bits, &value, 4);
  const uint32_t sign = (bits >> 16) & 0x8000u;
  const int exponent = static_cast<int>((bits >> 23) & 0xFF) - 127 + 15;
  if ((bits & 0x7FFFFFFFu) == 0 || exponent <= 0) return static_cast<uint16_t>(sign);
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
  uint32_t half = sign | (static_cast<uint32_t>(exponent) << 10) | ((bits >> 13) & 0x3FFu);
  if ((bits & 0x1FFFu) > 0x1000u || ((bits & 0x1FFFu) == 0x1000u && (half & 1u))) ++half;  // to the nearest, ties even
  return static_cast<uint16_t>(half);
}

}  // namespace ff7rt::test
