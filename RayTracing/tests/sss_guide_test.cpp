// Offline check of DLSS Ray Reconstruction's subsurface guide (src/reconstruction/sss_guide.cpp, sss_guide.hlsl) on
// capture 8760's subsurface recombine draw 36259 (captures/subsurface_f8760, from tools/rdc_scripts/rdc_inspect.py with
// RDC_SAVE=1: tex3099 the scene colour before the pass, tex8848 the draw's output, tex3045 and tex3042 G-buffers B and
// C, B8G8R8A8, C read through an sRGB view; tex8841 the pass's blurred half resolution texture). sss_guide_test
// <folder|--generated>
// [--gbv]
//   - the recombine as the pass's notes state it, worked out here from the capture's textures (the blurred texture
//     bilinear at the pixel centres), is the draw's own output on the subsurface pixels: the colour before the pass is
//     then that formula without the blur;
//   - the pass's guide is luminance(after - before) at every subsurface pixel (shading models 3, 5, 9) and exactly 0
//     at every other, in an R16_FLOAT texture of the scene colour's size at rest in NON_PIXEL_SHADER_RESOURCE, the
//     render target left in RENDER_TARGET, the count of passes moved on by one;
//   - the same on a view of another size with an odd width (the texture and rows made anew, the last word of a row
//     half used);
//   - a render target of another format is refused with its reason and nothing recorded.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "../src/reconstruction/sss_guide.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "../src/gpu/compute.hpp"
#include "gpu.hpp"
#include "textures.hpp"

namespace {

using ff7rt::test::HalfToFloat;

constexpr uint32_t kWidth = 1920, kHeight = 1080;

float SrgbToLinear(uint8_t byte) {
  const float c = static_cast<float>(byte) / 255.0f;
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// The capture's textures as the pixel shader reads them.
struct Scene {
  uint32_t width = 0, height = 0;
  std::vector<uint8_t> before, after, gbuffer_b, gbuffer_c;  // texels: RGBA16F, RGBA16F, BGRA8, BGRA8 (sRGB)

  void Half4(const std::vector<uint8_t>& texels, uint32_t x, uint32_t y, float out[4]) const {
    for (int c = 0; c < 4; ++c) {
      uint16_t h;
      memcpy(&h, texels.data() + (size_t{y} * width + x) * 8 + c * 2, 2);
      out[c] = HalfToFloat(h);
    }
  }
  uint32_t Model(uint32_t x, uint32_t y) const { return gbuffer_b[(size_t{y} * width + x) * 4 + 3] & 15u; }
  bool Subsurface(uint32_t x, uint32_t y) const {
    const uint32_t model = Model(x, y);
    return model == 3 || model == 5 || model == 9;
  }
  // The base colour the recombine multiplies the diffuse light by.
  void Base(uint32_t x, uint32_t y, float base[3]) const {
    const size_t at = (size_t{y} * width + x) * 4;
    const float metallic = static_cast<float>(gbuffer_b[at + 2]) / 255.0f;  // red
    for (int c = 0; c < 3; ++c)
      base[c] = SrgbToLinear(gbuffer_c[at + 2 - c]) * (Model(x, y) == 9 ? 1.0f : 1.0f - metallic);
  }
  // The diffuse light and the specular before the pass.
  void Split(uint32_t x, uint32_t y, float diffuse[3], float specular[3]) const {
    float lit[4];
    Half4(before, x, y, lit);
    const float luminance = 0.2126f * lit[0] + 0.7152f * lit[1] + 0.0722f * lit[2];
    const float f = std::clamp(std::max(1e-5f, lit[3]) / std::max(1e-5f, luminance), 0.0f, 1.0f);
    for (int c = 0; c < 3; ++c) {
      diffuse[c] = f * lit[c];
      specular[c] = (1 - f) * lit[c];
    }
  }
  float Guide(uint32_t x, uint32_t y) const {
    if (!Subsurface(x, y)) return 0;
    float base[3], diffuse[3], specular[3], out[4];
    Base(x, y, base);
    Split(x, y, diffuse, specular);
    Half4(after, x, y, out);
    float s[3];
    for (int c = 0; c < 3; ++c) s[c] = out[c] - (diffuse[c] * base[c] + specular[c]);
    return (s[0] + 2 * s[1] + s[2]) * 0.25f;
  }
  float AfterLuminance(uint32_t x, uint32_t y) const {
    float out[4];
    Half4(after, x, y, out);
    return (out[0] + 2 * out[1] + out[2]) * 0.25f;
  }
  // The window from (x0, y0) of w x h.
  Scene Crop(uint32_t x0, uint32_t y0, uint32_t w, uint32_t h) const {
    Scene s;
    s.width = w;
    s.height = h;
    const auto cut = [&](const std::vector<uint8_t>& texels, uint32_t bytes) {
      std::vector<uint8_t> out(size_t{w} * h * bytes);
      for (uint32_t y = 0; y < h; ++y)
        memcpy(out.data() + size_t{y} * w * bytes, texels.data() + (size_t{y0 + y} * width + x0) * bytes,
               size_t{w} * bytes);
      return out;
    };
    s.before = cut(before, 8);
    s.after = cut(after, 8);
    s.gbuffer_b = cut(gbuffer_b, 4);
    s.gbuffer_c = cut(gbuffer_c, 4);
    return s;
  }
};

// Analytic recombine. White incoming light splits evenly into diffuse and specular.
// A constant half-resolution blur eliminates sampling ambiguity, including at the border.
// The three channels exercise darkening, no change and brightening. All 16 model IDs
// occur with both metallic and non-metallic base colours and with high stencil bits.
void MakeScene(Scene& scene, std::vector<uint8_t>& blurred) {
  const size_t pixels = size_t{scene.width} * scene.height;
  scene.before.resize(pixels * 8);
  scene.after.resize(pixels * 8);
  scene.gbuffer_b.resize(pixels * 4);
  scene.gbuffer_c.resize(pixels * 4);
  blurred.resize(pixels * 2);
  const auto store = [](std::vector<uint8_t>& dst, size_t index, float value) {
    const auto half = ff7rt::test::FloatToHalf(value);
    memcpy(dst.data() + 2 * index, &half, sizeof(half));
  };
  constexpr float blur[] = {0.125f, 0.5f, 1.5f, 1.0f};
  for (size_t i = 0; i < pixels; ++i) {
    const size_t at = 4 * i;
    const unsigned model = (i % scene.width) % 16;
    const auto metal = static_cast<uint8_t>(((i / scene.width) % 3) * 85);
    scene.gbuffer_b[at + 2] = metal;
    scene.gbuffer_b[at + 3] = static_cast<uint8_t>(model | ((i / scene.width) & 0xf0));
    for (unsigned c = 0; c < 4; ++c) {
      if (i < pixels / 4) store(blurred, at + c, blur[c]);
      float light = c == 3 ? 0.5f : 1.0f;
      store(scene.before, at + c, light);
      if (c < 3) {
        const auto colour = static_cast<uint8_t>((i / 16 + c * 37) % 256);
        scene.gbuffer_c[at + 2 - c] = colour;
        if (model == 3 || model == 5 || model == 9) {
          const float base = SrgbToLinear(colour) * (model == 9 ? 1.0f : (255 - metal) / 255.0f);
          const float square = (1 - base) * (1 - base);
          light = 0.5f + base * (blur[c] + square * square * (0.5f - blur[c]));
        }
      }
      store(scene.after, at + c, light);
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  bool gbv = false, generated = false;
  std::filesystem::path folder;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--gbv") == 0) gbv = true;
    else if (std::strcmp(argv[i], "--generated") == 0) generated = true;
    else folder = argv[i];
  }
  if (folder.empty() != generated) {
    std::fprintf(stderr, "usage: sss_guide_test <folder|--generated> [--gbv]\n");
    return 2;
  }
  ff7rt::test::Checks check;
  Scene scene;
  scene.width = kWidth;
  scene.height = kHeight;
  std::vector<uint8_t> blurred;
  if (generated) {
    MakeScene(scene, blurred);
  } else {
    // Use a consistent set from either rdc_meshdispatch.py's subsurface export
    // or the original 8760 capture. Never mix inputs from separate replays.
    const bool named = std::filesystem::exists(folder / "before.bin");
    scene.before = ff7rt::test::ReadFile(folder / (named ? "before.bin" : "tex3099.bin"));
    scene.after = ff7rt::test::ReadFile(folder / (named ? "after.bin" : "tex8848.bin"));
    scene.gbuffer_b = ff7rt::test::ReadFile(folder / (named ? "gbuffer_b.bin" : "tex3045.bin"));
    scene.gbuffer_c = ff7rt::test::ReadFile(folder / (named ? "gbuffer_c.bin" : "tex3042.bin"));
    blurred = ff7rt::test::ReadFile(folder / (named ? "blurred.bin" : "tex8841.bin"));
  }
  const size_t pixels = size_t{kWidth} * kHeight;
  if (scene.before.size() != pixels * 8 || scene.after.size() != pixels * 8 || scene.gbuffer_b.size() != pixels * 4 ||
      scene.gbuffer_c.size() != pixels * 4 || blurred.size() != pixels * 2) {
    std::fprintf(stderr, "the capture's textures are not all in %s\n", folder.string().c_str());
    return 2;
  }

  // The recombine as stated: (D + w tint (blurred - D)) base + S, tint = 1 - (1 - base)^4, w = saturate(blurred
  // alpha)^4 (times a fade by depth, 1 but far away and at the pass's edges: the pixels it is not are the tail).
  {
    const uint32_t hw = kWidth / 2, hh = kHeight / 2;
    const auto blurred_at = [&](int x, int y, float out[4]) {
      x = std::clamp(x, 0, static_cast<int>(hw) - 1);
      y = std::clamp(y, 0, static_cast<int>(hh) - 1);
      for (int c = 0; c < 4; ++c) {
        uint16_t h;
        memcpy(&h, blurred.data() + (size_t{static_cast<uint32_t>(y)} * hw + static_cast<uint32_t>(x)) * 8 + c * 2, 2);
        out[c] = HalfToFloat(h);
      }
    };
    std::vector<float> errors;
    uint32_t subsurface = 0, copied_wrong = 0;
    for (uint32_t y = 0; y < kHeight; ++y) {
      for (uint32_t x = 0; x < kWidth; ++x) {
        float out[4];
        scene.Half4(scene.after, x, y, out);
        if (!scene.Subsurface(x, y)) {
          float lit[4];
          scene.Half4(scene.before, x, y, lit);
          copied_wrong += lit[0] != out[0] || lit[1] != out[1] || lit[2] != out[2];
          continue;
        }
        ++subsurface;
        const float fx = (static_cast<float>(x) + 0.5f) * 0.5f - 0.5f,
                    fy = (static_cast<float>(y) + 0.5f) * 0.5f - 0.5f;
        const int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
        const float ax = fx - static_cast<float>(ix), ay = fy - static_cast<float>(iy);
        float corners[4][4], blur[4];
        blurred_at(ix, iy, corners[0]);
        blurred_at(ix + 1, iy, corners[1]);
        blurred_at(ix, iy + 1, corners[2]);
        blurred_at(ix + 1, iy + 1, corners[3]);
        for (int c = 0; c < 4; ++c)
          blur[c] = (corners[0][c] * (1 - ax) + corners[1][c] * ax) * (1 - ay) +
                    (corners[2][c] * (1 - ax) + corners[3][c] * ax) * ay;
        float base[3], diffuse[3], specular[3];
        scene.Base(x, y, base);
        scene.Split(x, y, diffuse, specular);
        const float w = std::pow(std::clamp(blur[3], 0.0f, 1.0f), 4.0f);
        float worst = 0, level = 1e-3f;
        for (int c = 0; c < 3; ++c) {
          const float tint = 1 - std::pow(1 - base[c], 4.0f);
          const float stated = (diffuse[c] + w * tint * (blur[c] - diffuse[c])) * base[c] + specular[c];
          worst = std::max(worst, std::fabs(stated - out[c]));
          level = std::max(level, out[c]);
        }
        errors.push_back(worst / level);
      }
    }
    std::sort(errors.begin(), errors.end());
    const float median = errors.empty() ? 1 : errors[errors.size() / 2];
    const float ninety = errors.empty() ? 1 : errors[errors.size() * 9 / 10];
    std::printf(
        "the recombine as stated against the draw's output: %u subsurface pixels, relative error median "
        "%.4f, 90%% %.4f; other pixels not copied %u\n",
        subsurface, median, ninety, copied_wrong);
    check(subsurface > 20000, "the capture's subsurface pixels are not found");
    check(median < 0.003f && ninety < 0.006f, "the recombine is not what the pass's notes state");
    check(copied_wrong == 0, "pixels without a subsurface material are not copied by the draw");
  }

  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) {
    std::fprintf(stderr, "no Direct3D 12 device\n");
    return 2;
  }
  std::string error;
  if (!ff7rt::sss_guide::Initialize(gpu.device, &error)) {
    std::fprintf(stderr, "the subsurface guide: %s\n", error.c_str());
    return 2;
  }
  uint64_t stamp = 99;
  check(ff7rt::sss_guide::Texture(&stamp) == nullptr && stamp == 0, "a guide before any pass");

  ID3D12DescriptorHeap* heap = nullptr;
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  if (heap == nullptr) {
    std::fprintf(stderr, "no descriptor heap\n");
    return 2;
  }
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

  // A pass over `s` as the add-on records it after the draw, and its guide against the one worked out here.
  const auto run = [&](const Scene& s, const char* what, uint64_t stamp_after) {
    using ff7rt::test::UploadTextureArray;
    ID3D12Resource* before =
        UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, s.width, s.height, 1, 1, {s.before});
    ID3D12Resource* gbuffer_b =
        UploadTextureArray(gpu, DXGI_FORMAT_B8G8R8A8_UNORM, s.width, s.height, 1, 1, {s.gbuffer_b});
    ID3D12Resource* gbuffer_c =
        UploadTextureArray(gpu, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, s.width, s.height, 1, 1, {s.gbuffer_c});
    ID3D12Resource* after =
        UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, s.width, s.height, 1, 1, {s.after},
                           D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
    if (before == nullptr || gbuffer_b == nullptr || gbuffer_c == nullptr || after == nullptr) {
      check(false, std::string(what) + ": its textures were not made");
      return;
    }
    ID3D12Resource* const sources[3] = {before, gbuffer_b, gbuffer_c};
    for (UINT i = 0; i < 3; ++i) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
      h.ptr += SIZE_T{i} * increment;
      gpu.device->CreateShaderResourceView(sources[i], nullptr, h);
    }
    bool recorded = false;
    std::string why;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      ff7rt::sss_guide::Inputs in;
      D3D12_GPU_DESCRIPTOR_HANDLE h = heap->GetGPUDescriptorHandleForHeapStart();
      in.before = h;
      h.ptr += increment;
      in.gbuffer_b = h;
      h.ptr += increment;
      in.gbuffer_c = h;
      in.after = after;
      recorded = ff7rt::sss_guide::Record(list, in, &why);
    });
    check(recorded, std::string(what) + ": not recorded (" + why + ")");
    uint64_t now = 0;
    ID3D12Resource* texture = ff7rt::sss_guide::Texture(&now);
    check(now == stamp_after, std::string(what) + ": the count of passes is " + std::to_string(now));
    if (!recorded || texture == nullptr) {
      check(false, std::string(what) + ": no guide texture");
      return;
    }
    const D3D12_RESOURCE_DESC desc = texture->GetDesc();
    check(desc.Format == DXGI_FORMAT_R16_FLOAT && desc.Width == s.width && desc.Height == s.height,
          std::string(what) + ": the guide is not an R16_FLOAT texture of the scene colour's size");
    // (ReadTexture's barriers hold only if the texture rests where the pass says it leaves it; so with the target.)
    const std::vector<uint8_t> guide =
        ff7rt::test::ReadTexture(gpu, texture, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 2);
    const std::vector<uint8_t> target = ff7rt::test::ReadTexture(gpu, after, D3D12_RESOURCE_STATE_RENDER_TARGET, 8);
    check(target == s.after, std::string(what) + ": the render target changed");
    uint32_t subsurface = 0, wrong = 0, not_zero = 0;
    double sum_guide = 0, sum_abs = 0, sum_level = 0, worst = 0;
    for (uint32_t y = 0; y < s.height; ++y) {
      for (uint32_t x = 0; x < s.width; ++x) {
        uint16_t h;
        memcpy(&h, guide.data() + (size_t{y} * s.width + x) * 2, 2);
        const float got = HalfToFloat(h);
        if (!s.Subsurface(x, y)) {
          not_zero += h != 0;
          continue;
        }
        ++subsurface;
        const float expected = s.Guide(x, y), level = s.AfterLuminance(x, y);
        // The GPU's decoding of the base colour's sRGB (within 0.3% of the formula's here: the colour before is
        // the colour after less the guide) and the half float the guide is stored as.
        const float tolerance = 5e-3f * std::fabs(level - expected) + 1e-3f * std::fabs(expected) + 2e-5f;
        const float off = std::fabs(got - expected);
        worst = std::max(worst, static_cast<double>(off / std::max(level, 1e-4f)));
        wrong += !(off <= tolerance);
        sum_guide += got;
        sum_abs += std::fabs(got);
        sum_level += level;
      }
    }
    const double n = std::max<uint32_t>(subsurface, 1);
    std::printf(
        "%s (%ux%u): %u subsurface pixels, guide mean %+.5f, mean size %.5f against the colour's %.5f (%.1f%%); "
        "furthest from the expected %.5f of the colour; wrong %u, not 0 elsewhere %u\n",
        what, s.width, s.height, subsurface, sum_guide / n, sum_abs / n, sum_level / n,
        100.0 * sum_abs / std::max(sum_level, 1e-9), worst, wrong, not_zero);
    check(subsurface > 1000, std::string(what) + ": no subsurface pixels in the view");
    check(wrong == 0, std::string(what) + ": the guide is not luminance(after - before) at " + std::to_string(wrong) +
                          " subsurface pixels");
    check(not_zero == 0, std::string(what) + ": the guide is not 0 at " + std::to_string(not_zero) +
                             " pixels without a subsurface material");
    check(sum_abs / n > 1e-4, std::string(what) + ": the guide is empty on subsurface pixels");
    for (ID3D12Resource* r : {before, gbuffer_b, gbuffer_c, after}) r->Release();
  };

  run(scene, generated ? "generated view" : "the capture's view", 1);
  // Another size, odd across: the woman's face at the bar and the patrons behind her.
  run(scene.Crop(600, 300, 801, 599), "a view of another size", 2);
  run(scene, generated ? "generated view again" : "the capture's view again", 3);

  // A render target the pass does not take.
  {
    std::vector<uint8_t> bytes(size_t{64} * 64 * 4, 0);
    ID3D12Resource* other =
        ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R8G8B8A8_UNORM, 64, 64, 1, 1, {bytes},
                                        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
    bool recorded = true;
    std::string why;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      ff7rt::sss_guide::Inputs in;
      in.before = in.gbuffer_b = in.gbuffer_c = heap->GetGPUDescriptorHandleForHeapStart();
      in.after = other;
      recorded = ff7rt::sss_guide::Record(list, in, &why);
    });
    uint64_t now = 0;
    ff7rt::sss_guide::Texture(&now);
    std::printf("an R8G8B8A8 render target: %s (%s)\n", recorded ? "recorded" : "refused", why.c_str());
    check(!recorded && !why.empty() && now == 3, "a render target of another format is not refused");
    if (other != nullptr) other->Release();
  }

  ff7rt::sss_guide::Shutdown();
  heap->Release();
  const UINT64 debug_errors = gpu.DebugErrors();
  check(debug_errors == 0, "the debug layer reports errors");
  std::printf("sss_guide: %d failed checks, %llu debug errors\n", check.wrong,
              static_cast<unsigned long long>(debug_errors));
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
