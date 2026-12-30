// Offline check of DLSS Ray Reconstruction's guide for the game's blurs (src/reconstruction/blur_guide.cpp,
// blur_guide.hlsl), on pictures made here: noise a pixel, a part of it blurred along a line, the rest as the game's
// blur passes hand it on (R16G16B16A16_FLOAT in, R11G11B10_FLOAT out, rounded down or to the nearest). blur_guide_test
// [--gbv]
//   - nothing is wanted or made before the first Make; from then on one colour is kept a picture, the first blur's, and
//     none once Make is no longer called;
//   - the guide is luminance(after - before) where the picture was blurred, exactly 0 where it was only handed on, in
//   an
//     R16_FLOAT texture of the picture's size at rest in NON_PIXEL_SHADER_RESOURCE;
//   - a frame without a blur has no guide; a colour kept for another size than the upscaler's input gives none, and all
//     0 where the blur read a picture of another size than the upscaler's;
//   - the same with an R16G16B16A16_FLOAT input (a cut's), and on a second, odd size.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "../src/reconstruction/blur_guide.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "../src/gpu/compute.hpp"
#include "gpu.hpp"
#include "textures.hpp"

namespace {

using ff7rt::test::HalfToFloat;

uint16_t FloatToHalf(float f) {  // (positive, in the range of a half; to the nearest)
  if (!(f > 0)) return 0;
  int e = 0;
  const float m = std::frexp(f, &e);  // m in [0.5, 1)
  e += 14;
  if (e <= 0) return static_cast<uint16_t>(std::nearbyint(f * 16777216.0f));
  return static_cast<uint16_t>((static_cast<uint32_t>(e) << 10) +
                               (static_cast<uint32_t>(std::nearbyint(m * 2048.0f)) - 1024));
}

struct Picture {
  uint32_t width = 0, height = 0;
  std::vector<float> rgb;  // three a pixel

  std::vector<uint8_t> Wide() const {
    std::vector<uint8_t> out(size_t{width} * height * 8);
    for (size_t i = 0; i < size_t{width} * height; ++i) {
      uint16_t h[4] = {0, 0, 0, 0x3C00};
      for (int c = 0; c < 3; ++c) h[c] = FloatToHalf(rgb[i * 3 + c]);
      memcpy(out.data() + i * 8, h, 8);
    }
    return out;
  }
  std::vector<uint8_t> Packed(bool nearest) const {  // R11G11B10_FLOAT
    std::vector<uint8_t> out(size_t{width} * height * 4);
    for (size_t i = 0; i < size_t{width} * height; ++i) {
      uint32_t word = 0;
      for (int c = 0; c < 3; ++c) {
        const uint32_t drop = c == 2 ? 5 : 4;
        uint32_t h = FloatToHalf(rgb[i * 3 + c]);
        if (nearest) h += 1u << (drop - 1);
        word |= h >> drop << (c * 11);
      }
      memcpy(out.data() + i * 4, &word, 4);
    }
    return out;
  }
  float Luminance(size_t i) const { return (rgb[i * 3] + 2 * rgb[i * 3 + 1] + rgb[i * 3 + 2]) * 0.25f; }
};

Picture Noise(uint32_t width, uint32_t height) {
  std::mt19937 random(7);
  std::exponential_distribution<float> light(4.0f);
  Picture p{width, height, std::vector<float>(size_t{width} * height * 3)};
  for (float& v : p.rgb) v = light(random);
  std::fill_n(p.rgb.begin(), 60, 0.0f);  // (black stays black)
  return p;
}

// The middle third of the rows blurred along them, seven pixels wide.
Picture Blurred(const Picture& p) {
  Picture out = p;
  const int last = static_cast<int>(p.width) - 1;
  for (uint32_t y = p.height / 3; y < p.height * 2 / 3; ++y)
    for (uint32_t x = 0; x < p.width; ++x)
      for (size_t c = 0; c < 3; ++c) {
        float sum = 0;
        for (int k = -3; k <= 3; ++k)
          sum +=
              p.rgb[(size_t{y} * p.width + static_cast<size_t>(std::clamp(static_cast<int>(x) + k, 0, last))) * 3 + c];
        out.rgb[(size_t{y} * p.width + x) * 3 + c] = sum / 7;
      }
  return out;
}

}  // namespace

int main(int argc, char** argv) {
  const bool gbv = argc > 1 && std::strcmp(argv[1], "--gbv") == 0;
  ff7rt::test::Checks check;
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::fprintf(stderr, "no Direct3D 12 device\n");
    return 2;
  }
  namespace guide = ff7rt::blur_guide;
  std::string error;
  if (!guide::Initialize(gpu.device, &error)) {
    std::fprintf(stderr, "the blur guide: %s\n", error.c_str());
    return 2;
  }
  ID3D12DescriptorHeap* heap = nullptr;
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  if (heap == nullptr) {
    std::fprintf(stderr, "no descriptor heap\n");
    return 2;
  }
  uint64_t present = 100;

  // One picture: `sharp` read by the game's first blur (null: none), `input` given to the upscaler.
  const auto picture = [&](ID3D12Resource* sharp, ID3D12Resource* input, std::string* why) {
    ID3D12Resource* made = nullptr;
    ++present;
    why->clear();
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      if (sharp != nullptr && guide::Wanted(present)) {
        gpu.device->CreateShaderResourceView(sharp, nullptr, heap->GetCPUDescriptorHandleForHeapStart());
        list->SetDescriptorHeaps(1, &heap);
        std::string keep_why;
        check(guide::Keep(list, heap->GetGPUDescriptorHandleForHeapStart(), present, &keep_why), "kept: " + keep_why);
        check(!guide::Wanted(present) && !guide::Wanted(present + 2), "a picture's second blur is wanted too");
      }
      made = guide::Make(list, input, present, why);
    });
    return made;
  };

  const auto run = [&](uint32_t width, uint32_t height, const char* what) {
    const Picture sharp = Noise(width, height), blurred = Blurred(sharp);
    ID3D12Resource* const before =
        ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, 1, {sharp.Wide()});
    for (int kind = 0; kind < 3; ++kind) {
      const char* const kinds[3] = {"R11G11B10 rounded down", "R11G11B10 to the nearest", "R16G16B16A16"};
      const std::string name = std::string(what) + ", " + kinds[kind];
      ID3D12Resource* const input = ff7rt::test::UploadTextureArray(
          gpu, kind == 2 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R11G11B10_FLOAT, width, height, 1, 1,
          {kind == 2 ? blurred.Wide() : blurred.Packed(kind == 1)});
      if (before == nullptr || input == nullptr) {
        check(false, name + ": its textures were not made");
        return;
      }
      std::string why;
      if (kind == 0)
        check(picture(before, input, &why) == nullptr && !why.empty(), name + ": a guide from another size's colour");
      ID3D12Resource* const made = picture(before, input, &why);
      if (made == nullptr) {
        check(false, name + ": no guide (" + why + ")");
        continue;
      }
      const D3D12_RESOURCE_DESC desc = made->GetDesc();
      check(desc.Format == DXGI_FORMAT_R16_FLOAT && desc.Width == width && desc.Height == height,
            name + ": the guide is not an R16_FLOAT texture of the picture's size");
      const std::vector<uint8_t> texels =
          ff7rt::test::ReadTexture(gpu, made, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 2);
      uint32_t wrong = 0, not_zero = 0, blurs = 0;
      for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
          const size_t i = size_t{y} * width + x;
          uint16_t h;
          memcpy(&h, texels.data() + i * 2, 2);
          if (y < height / 3 || y >= height * 2 / 3) {
            not_zero += h != 0;
            continue;
          }
          ++blurs;
          const float a = blurred.Luminance(i), b = sharp.Luminance(i);
          wrong += !(std::fabs(HalfToFloat(h) - (a - b)) <= 0.035f * std::max(a, b) + 1e-4f);
        }
      }
      std::printf("%s (%ux%u): %u blurred pixels, wrong %u; not 0 at %u others\n", name.c_str(), width, height, blurs,
                  wrong, not_zero);
      check(wrong == 0, name + ": the guide is not luminance(after - before)");
      check(not_zero == 0, name + ": the guide is not 0 where nothing was blurred");
      check(picture(nullptr, input, &why) == nullptr, name + ": a guide for a frame without a blur");
      input->Release();
    }
    before->Release();
  };

  check(!guide::Wanted(present), "a colour is wanted before anything asked for a guide");
  run(640, 360, "a picture");
  run(333, 217, "another size");
  {
    // The blur read a picture of another size than the upscaler's input: nothing is known of any pixel.
    const Picture little = Noise(128, 72), large = Noise(333, 217);
    ID3D12Resource* const before =
        ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, 128, 72, 1, 1, {little.Wide()});
    ID3D12Resource* const input =
        ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R11G11B10_FLOAT, 333, 217, 1, 1, {large.Packed(false)});
    std::string why;
    ID3D12Resource* const made = picture(before, input, &why);
    check(made != nullptr, "another size's blur: no guide (" + why + ")");
    if (made != nullptr) {
      const auto texels = ff7rt::test::ReadTexture(gpu, made, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 2);
      check(std::all_of(texels.begin(), texels.end(), [](uint8_t b) { return b == 0; }),
            "another size's blur: the guide is not 0");
    }
    before->Release();
    input->Release();
  }
  check(guide::Wanted(present + 1) && !guide::Wanted(present + 50), "a colour is wanted though nothing asks any more");

  guide::Shutdown();
  heap->Release();
  const UINT64 debug_errors = gpu.DebugErrors();
  check(debug_errors == 0, "the debug layer reports errors");
  std::printf("blur_guide: %d failed checks, %llu debug errors\n", check.wrong,
              static_cast<unsigned long long>(debug_errors));
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
