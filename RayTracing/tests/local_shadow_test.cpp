// Offline test of ray-traced local-light shadows (src/local_shadow.hlsl, src/screen_pass.cpp) on frame 9367
// (The Hold, cruise ship):
//   1. Compute form (kLocalVisibility) vs the game's LightAttenuationTexture .z (byte 0 of B8G8R8A8) for shadowed
//      spotlight EID 24204: checks low acne/false-shadowing where the game is cleanly lit away from shadows, strong
//      agreement with the game's shadows, and per-shading-model breakdown.
//   2. Soft area-light RR sampling (local_soft = 1, SourceRadius disc over 32 frames): checks majority agreement with
//      centre ray, non-zero penumbra, and spatial/temporal white-noise decorrelation (|corr| <= 0.1) for DLSS-RR.
//   3. Tier 1 game form (screen::Pass::Record, Kind::kLocal, scissored to the light's projected CullSphere): checks
//      bit-for-bit match against the compute form inside the scissor box, untouched texels outside, game draw after
//      the pass bit-for-bit identical, and Fit != 0 leaving the texture completely untouched.
//   4. Tier 2 game form (screen::Pass::RecordLocalUnshadowed, Kind::kLocalComposite): end-to-end on R16G16B16A16_FLOAT
//      SceneColor verifying zero-pixel discard, lit/shadowed RGBA additive compositing (including alpha), outside-box
//      preservation, Fit != 0 fallback preserving unshadowed light, and full game graphics state restoration.
//   Optional --image <file>: 4-panel grayscale raw image (game .z | hard RT | 32-frame soft RT | diff).
//   Optional --timing: GPU timestamp benchmarks (no debug layer) for Tier 1 and Tier 2 across the main light and any
//      --more-lights uniforms.
// Exit code 0 when all checks pass and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "kFakeLocalPS.h"
#include "kLocalVisibility.h"
#include "kSunVS.h"
#include "kalm_scene.hpp"
#include "lamps.hpp"
#include "pixel_pass.hpp"
#include "screen_pass.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

using ff7rt::test::CheckPixelPass;
using ff7rt::test::PassTexture;
using ff7rt::test::PixelPassResult;

std::vector<std::string> SplitComma(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, ','))
    if (!item.empty()) out.push_back(item);
  return out;
}

uint16_t FloatToHalf(float f) {
  uint32_t x = 0;
  memcpy(&x, &f, 4);
  const uint32_t sign = (x >> 16) & 0x8000u;
  int32_t exp = static_cast<int32_t>((x >> 23) & 0xFFu) - 127 + 15;
  uint32_t mant = x & 0x7FFFFFu;
  if (exp <= 0) return static_cast<uint16_t>(sign);
  if (exp >= 31) return static_cast<uint16_t>(sign | 0x7C00u);
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

float HalfToFloat(uint16_t h) {
  const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
  const uint32_t exp = (h >> 10) & 0x1Fu;
  const uint32_t mant = h & 0x3FFu;
  uint32_t x = 0;
  if (exp == 0) {
    if (mant == 0)
      x = sign;
    else {
      float v = std::ldexp(static_cast<float>(mant), -24);
      return sign ? -v : v;
    }
  } else if (exp == 31) {
    x = sign | 0x7F800000u | (mant << 13);
  } else {
    x = sign | ((exp + 127 - 15) << 23) | (mant << 13);
  }
  float f = 0;
  memcpy(&f, &x, 4);
  return f;
}

// Same conservative CullSphere projection as src/addon_passes.cpp (ProjectCullSphereToScissor).
bool ProjectLampToScissor(const std::vector<uint8_t>& view_bytes, const ff7rt::lamps::Lamp& lamp, uint32_t width,
                          uint32_t height, D3D12_RECT* out_rect) {
  float m[16] = {}, pre[3] = {};
  memcpy(m, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP, sizeof(m));
  memcpy(pre, view_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  float centre[3] = {}, radius = 0.0f;
  ff7rt::lamps::CullSphere(lamp, centre, &radius);
  const float r = radius * 1.02f;
  if (!ff7rt::lamps::SphereInView(m, pre, centre, r)) return false;
  const D3D12_RECT full = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  const float tx = centre[0] + pre[0], ty = centre[1] + pre[1], tz = centre[2] + pre[2];
  const float cw = tx * m[3] + ty * m[7] + tz * m[11] + m[15];
  if (cw + r <= 1.0f) return false;
  float min_u = 1e9f, max_u = -1e9f, min_v = 1e9f, max_v = -1e9f;
  for (int ix = -1; ix <= 1; ix += 2) {
    for (int iy = -1; iy <= 1; iy += 2) {
      for (int iz = -1; iz <= 1; iz += 2) {
        const float x = tx + ix * r, y = ty + iy * r, z = tz + iz * r;
        const float w = x * m[3] + y * m[7] + z * m[11] + m[15];
        if (w <= 1.0f) {
          *out_rect = full;
          return true;
        }
        const float cx = x * m[0] + y * m[4] + z * m[8] + m[12];
        const float cy = x * m[1] + y * m[5] + z * m[9] + m[13];
        min_u = std::min(min_u, 0.5f + 0.5f * (cx / w));
        max_u = std::max(max_u, 0.5f + 0.5f * (cx / w));
        min_v = std::min(min_v, 0.5f - 0.5f * (cy / w));
        max_v = std::max(max_v, 0.5f - 0.5f * (cy / w));
      }
    }
  }
  const LONG pad = 4;
  out_rect->left = std::clamp<LONG>(static_cast<LONG>(std::floor(min_u * width)) - pad, 0, static_cast<LONG>(width));
  out_rect->top = std::clamp<LONG>(static_cast<LONG>(std::floor(min_v * height)) - pad, 0, static_cast<LONG>(height));
  out_rect->right = std::clamp<LONG>(static_cast<LONG>(std::ceil(max_u * width)) + pad, 0, static_cast<LONG>(width));
  out_rect->bottom = std::clamp<LONG>(static_cast<LONG>(std::ceil(max_v * height)) + pad, 0, static_cast<LONG>(height));
  return out_rect->right > out_rect->left && out_rect->bottom > out_rect->top;
}

// Expected B8G8R8A8 attenuation texture after Tier 1 LocalShadowPS inside `scissor`:
// outside `scissor` untouched; inside `scissor` R=255, G=255, B=vis, A=vis.
std::vector<uint8_t> LocalExpected(const std::vector<uint8_t>& attenuation, const std::vector<uint32_t>& visibility,
                                   uint32_t width, uint32_t height, const D3D12_RECT& scissor) {
  std::vector<uint8_t> expected = attenuation;
  for (uint32_t y = 0; y < height; ++y) {
    if (static_cast<LONG>(y) < scissor.top || static_cast<LONG>(y) >= scissor.bottom) continue;
    for (uint32_t x = 0; x < width; ++x) {
      if (static_cast<LONG>(x) < scissor.left || static_cast<LONG>(x) >= scissor.right) continue;
      const size_t i = size_t{y} * width + x;
      const uint32_t v = visibility[i];
      const uint8_t vis = (v == 0 || v == 2) ? 0 : 255;
      expected[i * 4 + 0] = vis;  // B (.z)
      expected[i * 4 + 1] = 255;  // G (.y)
      expected[i * 4 + 2] = 255;  // R (.x)
      expected[i * 4 + 3] = vis;  // A (.w)
    }
  }
  return expected;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 9) {
    std::printf("usage: local_shadow_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
                "<G-buffer A raw> <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> "
                "[--more-chains <c1,c2,...>] [--gbv] [--timing] [--image <file>] [--clearance <cm>] "
                "[--more-lights <u1,u2,...>]\n");
    return 2;
  }
  bool gbv = false, timing = false;
  std::string image;
  float clearance = 0.0f;
  std::vector<std::string> more_chains, more_lights;
  for (int i = 9; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--gbv") gbv = true;
    else if (arg == "--timing") timing = true;
    else if (arg == "--image" && i + 1 < argc) image = argv[++i];
    else if (arg == "--clearance" && i + 1 < argc) clearance = std::stof(argv[++i]);
    else if (arg == "--more-chains" && i + 1 < argc) more_chains = SplitComma(argv[++i]);
    else if (arg == "--more-lights" && i + 1 < argc) more_lights = SplitComma(argv[++i]);
  }

  ff7rt::test::KalmScene scene;
  scene.more_surveys = more_chains;
  std::string error;
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, "", !timing)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = scene.gpu;
  ff7rt::test::FakeGame& game = scene.game;
  ff7rt::test::Checks& check = scene.check;
  ff7rt::capture::Manager& manager = scene.manager;
  ff7rt::test::FakeFrames& frames = scene.frames();
  const uint32_t width = scene.width, height = scene.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;

  uint32_t stand_in = 0;
  const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
  const std::vector<uint8_t> gbuffer_b_raw = ff7rt::test::ReadFile(argv[6]);
  ID3D12Resource* gbuffer_a = ff7rt::test::PixelTexture(gpu, gbuffer_a_raw, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b = ff7rt::test::PixelTexture(gpu, gbuffer_b_raw, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> attenuation = ff7rt::test::ReadFile(argv[7]);
  const std::vector<uint8_t> light_bytes = ff7rt::test::ReadFile(argv[8]);
  if (!game.arena.Take(4, &stand_in) || gbuffer_a == nullptr || gbuffer_b == nullptr ||
      attenuation.size() < size_t{width} * height * 4 || light_bytes.size() < sizeof(ff7rt::lamps::GameUniforms)) {
    std::printf("missing inputs\n");
    return 2;
  }
  ff7rt::lamps::GameUniforms uniforms = {};
  memcpy(&uniforms, light_bytes.data(), sizeof(uniforms));
  ff7rt::lamps::Lamp lamp = {};
  if (!ff7rt::lamps::FromUniforms(uniforms, &lamp)) {
    std::printf("invalid local light uniforms\n");
    return 2;
  }

  scene.CheckWithDraws(8, true);

  // Compute root signature & PSO for kLocalVisibility (matching src/local_shadow.hlsl non-PIXEL bindings).
  D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                   D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&range)};
  for (UINT i = 1; i <= 4; ++i) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, ff7rt::screen::kConstants));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "local visibility", &error);
  ID3D12PipelineState* pso =
      root != nullptr ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalVisibility, sizeof(kLocalVisibility),
                                                     "local visibility", &error)
                      : nullptr;
  if (root == nullptr || pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }

  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_a, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu);

  ID3D12Resource* out = gpu.Uav(size_t{width} * height * 4);
  ID3D12Resource* light_cb = gpu.Upload(light_bytes);

  ff7rt::screen::Inputs local_constants;
  local_constants.kind = ff7rt::screen::Kind::kLocal;
  local_constants.normal_bias = 2.0f;
  local_constants.normal_scale = 0.002f;
  local_constants.light_bias = 1.0f;
  local_constants.hair_bias = 8.0f;
  local_constants.local_clearance = clearance;

  const auto trace = [&](ID3D12Resource* cb) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      list->SetComputeRootSignature(root);
      list->SetPipelineState(pso);
      list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
      list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
      manager.AlphaLimits(local_constants.alpha_limits);
      uint32_t constants[ff7rt::screen::kConstants];
      ff7rt::screen::PackConstants(local_constants, constants);
      constants[4] = width;
      list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, constants, 0);
      list->SetComputeRootConstantBufferView(8, cb->GetGPUVirtualAddress());
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    return gpu.ReadArray<uint32_t>(out, size_t{width} * height);
  };

  // --- Check 1: Compute visibility (centre ray) vs game attenuation .z (byte 0 of BGRA) ---
  const std::vector<uint32_t> ours = trace(light_cb);
  constexpr int kNear = 6;
  std::vector<uint8_t> rows(size_t{width} * height, 0), near_shadow(size_t{width} * height, 0);
  for (uint32_t y = 0; y < height; ++y) {
    int count = 0;
    const auto shadowed = [&](int x) { return attenuation[(size_t{y} * width + x) * 4 + 0] < 128 ? 1 : 0; };
    for (int x = 0; x < kNear && x < static_cast<int>(width); ++x) count += shadowed(x);
    for (int x = 0; x < static_cast<int>(width); ++x) {
      if (x + kNear < static_cast<int>(width)) count += shadowed(x + kNear);
      if (x - kNear - 1 >= 0) count -= shadowed(x - kNear - 1);
      rows[size_t{y} * width + static_cast<size_t>(x)] = count != 0;
    }
  }
  for (uint32_t x = 0; x < width; ++x) {
    int count = 0;
    for (int y = 0; y < kNear && y < static_cast<int>(height); ++y) count += rows[static_cast<size_t>(y) * width + x];
    for (int y = 0; y < static_cast<int>(height); ++y) {
      if (y + kNear < static_cast<int>(height)) count += rows[static_cast<size_t>(y + kNear) * width + x];
      if (y - kNear - 1 >= 0) count -= rows[static_cast<size_t>(y - kNear - 1) * width + x];
      near_shadow[static_cast<size_t>(y) * width + x] = count != 0;
    }
  }

  uint64_t facing = 0, away = 0, sky = 0, outside = 0;
  uint64_t ours_shadowed = 0, both_shadowed = 0, false_shadow = 0, false_in_penumbra = 0, missed = 0;
  uint64_t clean = 0, clean_shadowed = 0;
  for (size_t i = 0; i < ours.size(); ++i) {
    const uint8_t game_z = attenuation[i * 4 + 0];  // B (.z) of B8G8R8A8
    const uint32_t v = ours[i];
    if (v == 2) { ++away; continue; }
    if (v == 3) { ++sky; continue; }
    if (v == 4) { ++outside; continue; }
    ++facing;
    const bool lit = game_z >= 128;
    ours_shadowed += v == 0;
    both_shadowed += v == 0 && !lit;
    false_shadow += v == 0 && lit;
    false_in_penumbra += v == 0 && lit && game_z < 250;
    missed += v == 255 && !lit;
    if (game_z >= 250 && near_shadow[i] == 0) {
      ++clean;
      clean_shadowed += v == 0;
    }
  }
  const double false_rate = ours_shadowed ? double(false_shadow) / ours_shadowed : 0.0;
  const double clean_rate = clean ? double(clean_shadowed) / clean : 1.0;
  std::printf("local shadow (clearance %.1f cm): facing %llu (away %llu, outside %llu, sky %llu); we shadow %llu, "
              "%llu in the game's shadow too (%.2f%% lit in the game, %llu in its penumbra); game shadows we lack %llu\n"
              "  fully lit in the game away from shadows (%d px): %llu, shadowed by us %llu (%.3f%%)\n",
              clearance, static_cast<unsigned long long>(facing), static_cast<unsigned long long>(away),
              static_cast<unsigned long long>(outside), static_cast<unsigned long long>(sky),
              static_cast<unsigned long long>(ours_shadowed), static_cast<unsigned long long>(both_shadowed),
              100.0 * false_rate, static_cast<unsigned long long>(false_in_penumbra),
              static_cast<unsigned long long>(missed), kNear, static_cast<unsigned long long>(clean),
              static_cast<unsigned long long>(clean_shadowed), 100.0 * clean_rate);
  check(ours_shadowed > 10000, "too few shadowed pixels for local light 24204");
  check(clean > 100000, "too few cleanly lit pixels for local light 24204");
  check(clean_rate <= 0.005, "acne or fixture self-shadowing where game is cleanly lit: " +
                                 std::to_string(clean_shadowed) + " of " + std::to_string(clean));
  check(false_rate <= 0.06, "too many of our shadowed pixels are lit in the game: " +
                                std::to_string(false_shadow) + " of " + std::to_string(ours_shadowed));

  // --- Check 2: Soft area-light RR sampling (SourceRadius disc, 32 frames) ---
  const size_t n = size_t{width} * height;
  std::vector<double> soft_mean(n, 0.0);
  {
    constexpr uint32_t kFrames = 32;
    local_constants.local_soft = true;
    std::vector<std::vector<uint8_t>> disc_frames;
    disc_frames.reserve(kFrames);
    for (uint32_t f = 0; f < kFrames; ++f) {
      local_constants.local_frame = 900 + f;
      const std::vector<uint32_t> v = trace(light_cb);
      std::vector<uint8_t> lit(n, 0);
      for (size_t i = 0; i < n; ++i) {
        lit[i] = v[i] == 255;
        soft_mean[i] += lit[i] / static_cast<double>(kFrames);
      }
      disc_frames.push_back(std::move(lit));
    }
    local_constants.local_soft = false;
    local_constants.local_frame = 0;
    size_t rays = 0, agree = 0, penumbra = 0;
    std::vector<uint8_t> soft(n, 0);
    for (size_t i = 0; i < n; ++i) {
      if (ours[i] != 255 && ours[i] != 0) continue;
      ++rays;
      agree += (soft_mean[i] > 0.5) == (ours[i] == 255);
      soft[i] = soft_mean[i] > 0.0 && soft_mean[i] < 1.0;
      penumbra += soft[i];
    }
    const auto corr = [&](int dx, int dy, int df) {
      double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, count = 0;
      for (size_t f = 0; f + df < disc_frames.size(); ++f)
        for (uint32_t y = 0; y + dy < height; ++y)
          for (uint32_t x = 0; x + dx < width; ++x) {
            const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
            if (!soft[a_at] || !soft[b_at]) continue;
            const double a = disc_frames[f][a_at] - soft_mean[a_at];
            const double b = disc_frames[f + df][b_at] - soft_mean[b_at];
            sa += a; sb += b; sab += a * b; saa += a * a; sbb += b * b; ++count;
          }
      const double ca = saa - sa * sa / count, cb = sbb - sb * sb / count;
      return count > 1 && ca > 0 && cb > 0 ? (sab - sa * sb / count) / std::sqrt(ca * cb) : 0.0;
    };
    const double right = corr(1, 0, 0), below = corr(0, 1, 0), next = corr(0, 0, 1);
    std::printf("local soft RR form (SourceRadius %.1f cm, %u frames): majority agrees with centre ray on %.2f%% of "
                "%zu pixels; penumbra on %.2f%%; noise corr right %.3f, below %.3f, next %.3f\n",
                uniforms.source_radius, kFrames, rays ? 100.0 * agree / rays : 0.0, rays,
                rays ? 100.0 * penumbra / rays : 0.0, right, below, next);
    check(rays > 0 && agree >= rays * 0.98, "soft area-light majority disagrees too strongly with centre ray");
    check(penumbra > 5000 && penumbra < rays * 0.20,
          "soft area-light penumbra out of physical range (fixture clipping or zero softness)");
    check(std::fabs(right) <= 0.1 && std::fabs(below) <= 0.1 && std::fabs(next) <= 0.1,
          "soft local shadow noise is correlated across pixels or frames");
  }

  // Optional 4-panel grayscale image: game .z | hard RT | 32-frame soft RT | diff.
  if (!image.empty()) {
    std::vector<uint8_t> picture(size_t{width} * 4 * height, 0);
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint8_t gz = attenuation[i * 4 + 0];
        const uint32_t v = ours[i];
        picture[size_t{y} * width * 4 + x] = gz;
        picture[size_t{y} * width * 4 + width + x] = v == 255 ? 255 : v == 0 ? 0 : v == 2 ? 40 : 128;
        picture[size_t{y} * width * 4 + 2 * width + x] =
            (v == 0 || v == 255) ? static_cast<uint8_t>(std::clamp(soft_mean[i] * 255.0 + 0.5, 0.0, 255.0))
                                 : (v == 2 ? 40 : 128);
        uint8_t diff = 128;
        if (v == 0 || v == 255) {
          const bool lit = gz >= 128;
          diff = v == 0 && lit ? 0 : v == 255 && !lit ? 200 : 255;
        }
        picture[size_t{y} * width * 4 + 3 * width + x] = diff;
      }
    }
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {width * 4, height};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size());
  }

  // --- Check 3: Tier 1 screen::Pass::Record (Kind::kLocal, scissored to projected CullSphere + Fit != 0) ---
  D3D12_RECT proj_box = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  const bool in_view = ProjectLampToScissor(view_bytes, lamp, width, height, &proj_box);
  check(in_view, "projected CullSphere for visible light 24204 was culled");
  // Also exercise a strict sub-rect scissor so untouched-outside-scissor behaviour is proven bit-for-bit.
  const D3D12_RECT test_scissor = {std::max<LONG>(proj_box.left, static_cast<LONG>(width / 8)),
                                   std::max<LONG>(proj_box.top, static_cast<LONG>(height / 8)),
                                   std::min<LONG>(proj_box.right, static_cast<LONG>(width * 7 / 8)),
                                   std::min<LONG>(proj_box.bottom, static_cast<LONG>(height * 7 / 8))};
  {
    const std::vector<uint8_t> expected = LocalExpected(attenuation, ours, width, height, test_scissor);
    const PassTexture local_tex = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &expected};
    ff7rt::screen::Inputs in;
    in.kind = ff7rt::screen::Kind::kLocal;
    in.view = view->GetGPUVirtualAddress();
    in.light = light_cb->GetGPUVirtualAddress();
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    manager.AlphaLimits(in.alpha_limits);
    in.local_clearance = clearance;
    in.own_scissor = true;
    in.scissor = test_scissor;
    std::string why;
    const PixelPassResult r = CheckPixelPass(gpu, game.arena, stand_in, in, depth, gbuffer_a, gbuffer_b, nullptr,
                                             local_tex, width, height, &why);
    std::printf("Tier 1 pass in game form (scissor %ld,%ld..%ld,%ld): %s; texels differ %llu; game draw differs %llu\n",
                test_scissor.left, test_scissor.top, test_scissor.right, test_scissor.bottom,
                r.ran ? "ran" : why.c_str(), static_cast<unsigned long long>(r.differ),
                static_cast<unsigned long long>(r.draw_differs));
    check(r.ran, "Tier 1 pass did not run: " + why);
    check(r.differ == 0, "Tier 1 pass texels differ from compute form (or touched outside scissor)");
    check(r.draw_differs == 0, "Tier 1 pass did not restore game graphics state");

    // Fit != 0 must discard and leave attenuation 100% untouched.
    ID3D12Resource* verdict = gpu.Uav(64, 1);
    ff7rt::screen::Inputs unfit = in;
    unfit.fit = verdict->GetGPUVirtualAddress();
    const PassTexture unchanged = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &attenuation};
    std::string unfit_why;
    const PixelPassResult u = CheckPixelPass(gpu, game.arena, stand_in, unfit, depth, gbuffer_a, gbuffer_b, nullptr,
                                             unchanged, width, height, &unfit_why);
    verdict->Release();
    std::printf("Tier 1 pass with Fit != 0: %s; texels differ %llu\n", u.ran ? "ran" : unfit_why.c_str(),
                static_cast<unsigned long long>(u.differ));
    check(u.ran && u.differ == 0, "Tier 1 pass modified attenuation when Fit != 0");
  }

  // --- Check 4: Tier 2 screen::Pass::RecordLocalUnshadowed (end-to-end R16G16B16A16_FLOAT) ---
  {
    ID3D12Device* device = gpu.device;
    ff7rt::screen::Pass pass;
    std::string pass_err;
    check(pass.Initialize(device, &pass_err), "screen::Pass::Initialize failed: " + pass_err);

    // SceneColor (R16G16B16A16_FLOAT) initialized to exact power-of-two half4 B = (0.25, 0.50, 0.75, 0.125).
    D3D12_HEAP_PROPERTIES def_heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC sc_desc = {};
    sc_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    sc_desc.Width = width;
    sc_desc.Height = height;
    sc_desc.DepthOrArraySize = 1;
    sc_desc.MipLevels = 1;
    sc_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ID3D12Resource* scene_color = nullptr;
    device->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &sc_desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                    nullptr, IID_PPV_ARGS(&scene_color));
    ID3D12DescriptorHeap* rtv_heap = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC rhd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    device->CreateDescriptorHeap(&rhd, IID_PPV_ARGS(&rtv_heap));
    const D3D12_CPU_DESCRIPTOR_HANDLE sc_rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(scene_color, nullptr, sc_rtv);

    // Fake unshadowed light draw: root constant b0 (float4 color), additive ONE/ONE onto R16G16B16A16_FLOAT.
    std::string rs_err;
    ID3D12RootSignature* fake_root = ff7rt::compute::MakeRootSignature(
        device, {ff7rt::compute::RootConstants(0, 0, 4, D3D12_SHADER_VISIBILITY_PIXEL)}, "fake local", &rs_err);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = fake_root;
    pso_desc.VS = {kSunVS, sizeof(kSunVS)};
    pso_desc.PS = {kFakeLocalPS, sizeof(kFakeLocalPS)};
    pso_desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    pso_desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    pso_desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
    pso_desc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    pso_desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.SampleMask = 0xFFFFFFFFu;
    pso_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_desc.RasterizerState.DepthClipEnable = TRUE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    pso_desc.SampleDesc.Count = 1;
    ID3D12PipelineState* fake_pso = nullptr;
    const HRESULT hr_pso = device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&fake_pso));
    if (fake_root == nullptr || fake_pso == nullptr) {
      std::printf("fake local pipeline failed: root=%p pso=%p hr=0x%08lx err=%s\n", static_cast<void*>(fake_root),
                  static_cast<void*>(fake_pso), static_cast<unsigned long>(hr_pso), rs_err.c_str());
      gpu.DebugErrors();
      return 2;
    }

    // Place depth/gbuffer_a/gbuffer_b SRVs in game.arena (the bound heap).
    device->CreateShaderResourceView(depth, nullptr, game.arena.Cpu(stand_in + 0));
    device->CreateShaderResourceView(gbuffer_a, nullptr, game.arena.Cpu(stand_in + 1));
    device->CreateShaderResourceView(gbuffer_b, nullptr, game.arena.Cpu(stand_in + 2));

    const float base_c[4] = {0.25f, 0.50f, 0.75f, 0.125f};
    const float light_c[4] = {0.50f, 0.25f, 0.125f, 0.375f};
    uint32_t light_c_bits[4];
    memcpy(light_c_bits, light_c, sizeof(light_c));
    const uint16_t base_h[4] = {FloatToHalf(base_c[0]), FloatToHalf(base_c[1]), FloatToHalf(base_c[2]),
                                FloatToHalf(base_c[3])};
    const uint16_t sum_h[4] = {FloatToHalf(base_c[0] + light_c[0]), FloatToHalf(base_c[1] + light_c[1]),
                               FloatToHalf(base_c[2] + light_c[2]), FloatToHalf(base_c[3] + light_c[3])};
    const D3D12_VIEWPORT full_vp = {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT full_sc = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};

    ff7rt::screen::GameState gs;
    gs.root_signature = fake_root;
    gs.args.resize(1);
    gs.args[0] = {ff7rt::screen::GameState::RootArg::Kind::kConstants, 0,
                  {light_c_bits[0], light_c_bits[1], light_c_bits[2], light_c_bits[3]}};
    gs.pipeline = fake_pso;
    gs.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    gs.render_target_count = 1;
    gs.render_targets[0] = sc_rtv;
    gs.viewport_count = 1;
    gs.viewports[0] = full_vp;
    gs.scissor_count = 1;
    gs.scissors[0] = full_sc;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT64 total = 0;
    device->GetCopyableFootprints(&sc_desc, 0, 1, 0, &fp, nullptr, nullptr, &total);
    ID3D12Resource* readback = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(total), D3D12_RESOURCE_FLAG_NONE);
    ID3D12Resource* fit_ok = gpu.Uav(64, 0);
    ID3D12Resource* fit_bad = gpu.Uav(64, 1);

    const D3D12_RESOURCE_STATES kShaderResource =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    const auto run_tier2 = [&](ID3D12Resource* fit_buf, bool follow_draw, bool* ok, std::string* why) {
      ff7rt::screen::Inputs in;
      in.kind = ff7rt::screen::Kind::kLocalComposite;
      in.depth = game.arena.Gpu(stand_in + 0);
      in.gbuffer_a = game.arena.Gpu(stand_in + 1);
      in.gbuffer_b = game.arena.Gpu(stand_in + 2);
      in.view = view->GetGPUVirtualAddress();
      in.light = light_cb->GetGPUVirtualAddress();
      in.tlas = manager.tlas()->GetGPUVirtualAddress();
      in.records = manager.records()->GetGPUVirtualAddress();
      in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
      in.masks = manager.masks()->GetGPUVirtualAddress();
      manager.AlphaLimits(in.alpha_limits);
      in.local_clearance = clearance;
      in.fit = fit_buf->GetGPUVirtualAddress();
      const ff7rt::screen::DrawCall draw = {false, 3, 1, 0, 0, 0};
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
          ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderResource);
        list->ClearRenderTargetView(sc_rtv, base_c, 0, nullptr);
        list->SetDescriptorHeaps(1, &game.arena.heap);
        list->SetGraphicsRootSignature(fake_root);
        list->SetGraphicsRoot32BitConstants(0, 4, light_c_bits, 0);
        list->SetPipelineState(fake_pso);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->RSSetViewports(1, &full_vp);
        list->RSSetScissorRects(1, &full_sc);
        list->OMSetRenderTargets(1, &sc_rtv, FALSE, nullptr);
        *ok = pass.RecordLocalUnshadowed(list, in, gs, scene_color, test_scissor, draw, why);
        // Optional post-pass draw WITHOUT rebinding any graphics state (verifies RestoreGame).
        if (follow_draw) list->DrawInstanced(3, 1, 0, 0);
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
          ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ff7rt::compute::Transition(list, scene_color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src = {scene_color, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION dst = {readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        dst.PlacedFootprint = fp;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        ff7rt::compute::Transition(list, scene_color, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                   D3D12_RESOURCE_STATE_RENDER_TARGET);
      });
      std::vector<uint16_t> pixels(size_t{width} * height * 4);
      void* mapped = nullptr;
      D3D12_RANGE rr = {0, static_cast<size_t>(total)};
      const HRESULT hr_map = readback->Map(0, &rr, &mapped);
      if (FAILED(hr_map) || mapped == nullptr) {
        std::printf("readback Map failed: hr=0x%08lx removed=0x%08lx\n", static_cast<unsigned long>(hr_map),
                    static_cast<unsigned long>(device->GetDeviceRemovedReason()));
        gpu.DebugErrors();
        return pixels;
      }
      for (uint32_t y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t{y} * width * 4,
               static_cast<const uint8_t*>(mapped) + size_t{y} * fp.Footprint.RowPitch, size_t{width} * 8);
      D3D12_RANGE none_r = {0, 0};
      readback->Unmap(0, &none_r);
      return pixels;
    };

    const auto eq4 = [](const uint16_t* a, const uint16_t* b) {
      return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
    };

    // 4a. Fit == 0
    bool ok = false;
    std::string why;
    const std::vector<uint16_t> out_ok = run_tier2(fit_ok, false, &ok, &why);
    uint64_t bad_outside = 0, bad_odd = 0, bad_lit = 0, bad_shadowed = 0, bad_away = 0;
    uint64_t checked_lit = 0, checked_shadowed = 0;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint16_t* p = out_ok.data() + i * 4;
        const bool inside = static_cast<LONG>(x) >= test_scissor.left && static_cast<LONG>(x) < test_scissor.right &&
                            static_cast<LONG>(y) >= test_scissor.top && static_cast<LONG>(y) < test_scissor.bottom;
        if (!inside) {
          bad_outside += !eq4(p, base_h);
          continue;
        }
        if ((x & 1u) != 0u) {
          bad_odd += !eq4(p, base_h);
          continue;
        }
        const uint32_t v = ours[i];
        if (v == 0) {
          ++checked_shadowed;
          bad_shadowed += !eq4(p, base_h);
        } else if (v == 2) {
          // LocalCompositePS traces facing-away pixels (force_facing = true), so result is exact B or exact B + L.
          bad_away += (!eq4(p, base_h) && !eq4(p, sum_h));
        } else {
          ++checked_lit;
          bad_lit += !eq4(p, sum_h);
        }
      }
    }
    std::printf("Tier 2 RecordLocalUnshadowed (Fit == 0): %s; checked %llu lit, %llu shadowed; errors: outside %llu, "
                "zero-discard %llu, lit %llu, shadowed %llu, away-corrupt %llu\n",
                ok ? "ran" : why.c_str(), static_cast<unsigned long long>(checked_lit),
                static_cast<unsigned long long>(checked_shadowed), static_cast<unsigned long long>(bad_outside),
                static_cast<unsigned long long>(bad_odd), static_cast<unsigned long long>(bad_lit),
                static_cast<unsigned long long>(bad_shadowed), static_cast<unsigned long long>(bad_away));
    check(ok, "Tier 2 RecordLocalUnshadowed did not run: " + why);
    check(checked_lit > 10000 && checked_shadowed > 5000, "Tier 2 checked too few lit or shadowed pixels");
    check(bad_outside == 0 && bad_odd == 0 && bad_lit == 0 && bad_shadowed == 0 && bad_away == 0,
          "Tier 2 SceneColor mismatch");

    // 4b. Fit != 0 fallback (must preserve unshadowed light B + L on all even pixels inside box).
    bool ok_unfit = false;
    std::string why_unfit;
    const std::vector<uint16_t> out_unfit = run_tier2(fit_bad, false, &ok_unfit, &why_unfit);
    uint64_t bad_fallback = 0;
    for (uint32_t y = 0; y < height; ++y) {
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint16_t* p = out_unfit.data() + i * 4;
        const bool inside = static_cast<LONG>(x) >= test_scissor.left && static_cast<LONG>(x) < test_scissor.right &&
                            static_cast<LONG>(y) >= test_scissor.top && static_cast<LONG>(y) < test_scissor.bottom;
        const uint16_t* exp = (inside && (x & 1u) == 0u) ? sum_h : base_h;
        bad_fallback += !eq4(p, exp);
      }
    }
    std::printf("Tier 2 RecordLocalUnshadowed (Fit != 0 fallback): %s; errors %llu\n",
                ok_unfit ? "ran" : why_unfit.c_str(), static_cast<unsigned long long>(bad_fallback));
    check(ok_unfit && bad_fallback == 0, "Tier 2 Fit != 0 fallback did not preserve unshadowed light");

    // 4c. Post-pass state restoration: draw directly after RecordLocalUnshadowed without rebinding anything; pixel
    // (0, 0) (outside test_scissor) must receive B + L, proving RTV, PSO, root sig, constants, topology & full scissor.
    bool ok_follow = false;
    std::string why_follow;
    const std::vector<uint16_t> out_follow = run_tier2(fit_ok, true, &ok_follow, &why_follow);
    const bool restored = ok_follow && eq4(out_follow.data(), sum_h) && eq4(out_follow.data() + 4, base_h);
    std::printf("Tier 2 post-pass game state restore: %s (pixel 0,0 = %.3f,%.3f,%.3f,%.3f)\n",
                restored ? "ok" : "FAILED", HalfToFloat(out_follow[0]), HalfToFloat(out_follow[1]),
                HalfToFloat(out_follow[2]), HalfToFloat(out_follow[3]));
    check(restored, "Tier 2 RecordLocalUnshadowed did not restore game graphics state");

    // --- Optional --timing GPU benchmark (no debug layer) ---
    if (timing) {
      UINT64 freq = 0;
      gpu.queue()->GetTimestampFrequency(&freq);
      D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 64, 0};
      ID3D12QueryHeap* qh = nullptr;
      device->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
      ID3D12Resource* qrb = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 64 * 8, D3D12_RESOURCE_FLAG_NONE);

      // Prepare B8G8R8A8 target for Tier 1 timing.
      D3D12_RESOURCE_DESC att_desc = sc_desc;
      att_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      ID3D12Resource* att_tex = nullptr;
      device->CreateCommittedResource(&def_heap, D3D12_HEAP_FLAG_NONE, &att_desc, kShaderResource, nullptr,
                                      IID_PPV_ARGS(&att_tex));

      struct BenchLight {
        std::string name;
        ID3D12Resource* cb;
        D3D12_RECT box;
      };
      std::vector<BenchLight> lights;
      lights.push_back({argv[8], light_cb, proj_box});
      for (const std::string& p : more_lights) {
        const std::vector<uint8_t> b = ff7rt::test::ReadFile(p);
        if (b.size() < sizeof(ff7rt::lamps::GameUniforms)) continue;
        ff7rt::lamps::GameUniforms u = {};
        memcpy(&u, b.data(), sizeof(u));
        ff7rt::lamps::Lamp l = {};
        D3D12_RECT box = {};
        if (ff7rt::lamps::FromUniforms(u, &l) && ProjectLampToScissor(view_bytes, l, width, height, &box))
          lights.push_back({p, gpu.Upload(b), box});
      }

      const auto measure_ms = [&](const std::function<void(ID3D12GraphicsCommandList*)>& body) {
        std::vector<double> times;
        for (int it = 0; it < 18; ++it) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
              ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderResource);
            list->SetDescriptorHeaps(1, &game.arena.heap);
            list->SetGraphicsRootSignature(fake_root);
            list->SetGraphicsRoot32BitConstants(0, 4, light_c_bits, 0);
            list->SetPipelineState(fake_pso);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->RSSetViewports(1, &full_vp);
            list->RSSetScissorRects(1, &full_sc);
            list->OMSetRenderTargets(1, &sc_rtv, FALSE, nullptr);
            list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
            body(list);
            list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            list->ResolveQueryData(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, qrb, 0);
            for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
              ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          });
          uint64_t ts[2] = {};
          void* m = nullptr;
          D3D12_RANGE rr = {0, 16};
          qrb->Map(0, &rr, &m);
          memcpy(ts, m, 16);
          D3D12_RANGE nr = {0, 0};
          qrb->Unmap(0, &nr);
          if (it >= 2) times.push_back(double(ts[1] - ts[0]) * 1000.0 / double(freq));
        }
        std::sort(times.begin(), times.end());
        return times[times.size() / 2];
      };

      ff7rt::screen::Inputs tin;
      tin.kind = ff7rt::screen::Kind::kLocal;
      tin.target = att_tex;
      tin.target_state = kShaderResource;
      tin.depth = game.arena.Gpu(stand_in + 0);
      tin.gbuffer_a = game.arena.Gpu(stand_in + 1);
      tin.gbuffer_b = game.arena.Gpu(stand_in + 2);
      tin.view = view->GetGPUVirtualAddress();
      tin.tlas = manager.tlas()->GetGPUVirtualAddress();
      tin.records = manager.records()->GetGPUVirtualAddress();
      tin.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
      tin.masks = manager.masks()->GetGPUVirtualAddress();
      manager.AlphaLimits(tin.alpha_limits);
      tin.local_soft = true;
      tin.local_frame = 100;
      tin.local_clearance = clearance;
      tin.fit = fit_ok->GetGPUVirtualAddress();
      tin.own_scissor = true;

      // Tier 1 main light
      const double t1_main = measure_ms([&](ID3D12GraphicsCommandList* list) {
        tin.light = lights[0].cb->GetGPUVirtualAddress();
        tin.scissor = lights[0].box;
        std::string w;
        pass.Record(list, tin, gs, &w);
      });
      // Tier 1 all lights combined
      const double t1_all = measure_ms([&](ID3D12GraphicsCommandList* list) {
        for (const BenchLight& bl : lights) {
          tin.light = bl.cb->GetGPUVirtualAddress();
          tin.scissor = bl.box;
          std::string w;
          pass.Record(list, tin, gs, &w);
        }
      });
      // Tier 2 main light
      const ff7rt::screen::DrawCall draw = {false, 3, 1, 0, 0, 0};
      const double t2_main = measure_ms([&](ID3D12GraphicsCommandList* list) {
        tin.kind = ff7rt::screen::Kind::kLocalComposite;
        tin.light = lights[0].cb->GetGPUVirtualAddress();
        std::string w;
        pass.RecordLocalUnshadowed(list, tin, gs, scene_color, lights[0].box, draw, &w);
      });
      std::printf("timing (1920x1080, soft RR, median of 16): Tier 1 main %.3f ms (box %ldx%ld), Tier 1 %zu lights "
                  "%.3f ms, Tier 2 main %.3f ms\n",
                  t1_main, lights[0].box.right - lights[0].box.left, lights[0].box.bottom - lights[0].box.top,
                  lights.size(), t1_all, t2_main);

      for (size_t i = 1; i < lights.size(); ++i) lights[i].cb->Release();
      att_tex->Release();
      qrb->Release();
      qh->Release();
    }

    fit_bad->Release();
    fit_ok->Release();
    readback->Release();
    fake_pso->Release();
    fake_root->Release();
    rtv_heap->Release();
    scene_color->Release();
    pass.Shutdown();
  }

  light_cb->Release();
  out->Release();
  heap->Release();
  pso->Release();
  root->Release();
  gbuffer_a->Release();
  gbuffer_b->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
