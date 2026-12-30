// Offline test of the sun's visibility by ray tracing (src/direct/sun_shadow.hlsl; docs/plan.md, "Stage 2 design") on
// the Kalm frame: the capture builds Kalm's groups 12-13 and its characters and props (as tests/manager_test.cpp does),
// the check's TLAS holds them, and one ray per pixel goes toward the sun (DeferredLightUniforms_Direction of the sun's
// draw 14481) from the scene depth, with G-buffer A's normals and G-buffer B's shading models
// (src/direct/sun_shadow.hlsl: hair, skin and foliage get their own rays). Against the game's shadows
// (LightAttenuationTexture .x just before 14481: its static shadow map and cascades, docs/recon.md "The sun's shadow
// texture"): our scene is only part of Kalm's, so a shadow the game has and we lack says nothing here. What we check
// (docs/recon.md, "Our sun shadows against the game's"):
//  - where the game is fully lit (.x >= 250) with no shadow of its own within 6 pixels, at least 99.8% of our pixels
//    are lit: acne from our ray offsets or occluders the game does not cast with would show here (the rest is contact
//    shadows the game's depth bias loses);
//  - of the pixels facing the sun that we shadow, at most 2.5% are lit in the game (.x >= 128): the game's shadows are
//    blurred over several pixels and ours are sharp, so thin occluders and shadow edges differ by that much.
// The sections the game does not cast with (casters.txt in the draws reference, tools/export_casters.py) are left out
// of the sun's rays as the add-on leaves them out.
// The same counts per shading model (Kalm: default lit, preintegrated skin, hair, cloth, eye) are printed, and for hair
// and skin, which get a ray whatever they face, the counts of those facing away.
// With the sun's shadow passes' draws (stage 2 build 3, casters out of view: docs/recon.md, "The sun's shadow passes'
// draws"), the scene traced again with them: the pixels only they shadow, nearly all in the game's shadow too, and no
// pixel lit that was shadowed; the rest of the test then traces with them.
// The sun's pass in game form (src/direct/screen_pass.cpp) against the compute form, in a stand-in for the game's draw,
// alone and in frames of its own (several views, lists submitted late). (The AO's checks, stage 3, are
// tests/ao_test.cpp's since 2026-11-21; both trace the scene of tests/kalm_scene.hpp.) sun_shadow_test <survey
// reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw>
//                 <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> [--gbv] [--image <file>]
//                 [--detail <file>] [--hair-bias <cm>] [--offset-scale <factor>] [--compare-only] [--shadow-draws
//                 <shadow passes' draws reference>]
//   The raws are tools/rdc_textures.py's mip 0 of G-buffer A (R10G10B10A2), G-buffer B (B8G8R8A8) and
//   LightAttenuationTexture (B8G8R8A8).
//   --image: the game's .x, ours and where they differ, side by side (grayscale).
// The masked characters' and props' masks (draws reference: casters.txt, masks.txt) are checked against a decode of
// their BC4 mip: the copy keeps a cell where the mip sampled bilinearly at its centre is at least one half.
//   --detail: for the diagnosis, the rays' hits (sun_shadow.hlsl, DETAIL) and the TLAS's instances: uint32 width,
//   height, environment instances, character and prop instances, then 32 bytes a pixel, then 64 bytes an instance.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "direct/screen_pass.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kSunVisibility.h"
#include "kSunVisibilityDetail.h"
#include "kalm_scene.hpp"
#include "pixel_pass.hpp"
#include "textures.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::CheckPixelPass;
using ff7rt::test::PassTexture;
using ff7rt::test::PixelPassResult;

// The sun's expected texture: .x and .y the compute form's visibility (255 lit or sky, 0 otherwise), .z and .w the
// game's as they were.
std::vector<uint8_t> SunExpected(const std::vector<uint8_t>& attenuation, const std::vector<uint32_t>& visibility) {
  std::vector<uint8_t> expected = attenuation;
  for (size_t i = 0; i < visibility.size(); ++i) {
    const uint8_t v = visibility[i] == 255 || visibility[i] == 3 ? 255 : 0;
    expected[i * 4 + 2] = v;  // R (.x)
    expected[i * 4 + 1] = v;  // G (.y)
  }
  return expected;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 9) {
    std::printf(
        "usage: sun_shadow_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
        "<G-buffer A raw> <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> [--gbv] "
        "[--image <file>] [--detail <file>] [--hair-bias <cm>] [--offset-scale <factor>] [--compare-only] "
        "[--shadow-draws <folder>] [--more <survey>]...\n");
    return 2;
  }
  bool gbv = false, timing = false;  // --timing: no debug layer, for the GPU times as in the game
  std::string image, detail, shadow_folder;
  bool compare_only = false;
  float hair_bias = ff7rt::kHairStart, offset_scale = 1.0f;
  ff7rt::test::KalmScene kalm;
  for (int i = 9; i < argc; ++i) {
    if (std::string(argv[i]) == "--more" && i + 1 < argc) {
      kalm.more_surveys.emplace_back(argv[++i]);
      continue;
    }
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--timing") timing = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
    if (std::string(argv[i]) == "--detail" && i + 1 < argc) detail = argv[++i];
    if (std::string(argv[i]) == "--compare-only") compare_only = true;
    if (std::string(argv[i]) == "--offset-scale" && i + 1 < argc) offset_scale = std::stof(argv[++i]);
    if (std::string(argv[i]) == "--hair-bias" && i + 1 < argc) hair_bias = std::stof(argv[++i]);
    if (std::string(argv[i]) == "--shadow-draws" && i + 1 < argc) shadow_folder = argv[++i];
  }
  // The scene: Kalm's groups and its characters and props (in frames as the game draws them), in the check's TLAS.

  std::string error;
  if (!kalm.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, shadow_folder, !timing)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = kalm.gpu;
  ff7rt::test::FakeGame& game = kalm.game;
  ff7rt::test::FakeDraws& draws = kalm.draws;
  ff7rt::test::FakeDraws& shadow_draws = kalm.shadow_draws;
  ff7rt::test::Checks& check = kalm.check;
  ff7rt::capture::Manager& manager = kalm.manager;
  ff7rt::test::FakeFrames& frames = kalm.frames();
  // Every descriptor in the game's heap, as in game (its one online heap): the characters' and props', and the stand-in
  // sun draw's four (CheckPixelPass).
  uint32_t stand_in = 0;
  const int kB = static_cast<int>(PassKind::kBase);
  const uint32_t width = kalm.width, height = kalm.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;
  ID3D12Resource* gbuffer =
      ff7rt::test::PixelTexture(gpu, ff7rt::test::ReadFile(argv[5]), width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  const std::vector<uint8_t> gbuffer_b_raw = ff7rt::test::ReadFile(argv[6]);
  ID3D12Resource* gbuffer_b = ff7rt::test::PixelTexture(gpu, gbuffer_b_raw, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> attenuation = ff7rt::test::ReadFile(argv[7]);
  const std::vector<uint8_t> light = ff7rt::test::ReadFile(argv[8]);
  if (!game.arena.Take(4, &stand_in) || gbuffer == nullptr || gbuffer_b == nullptr ||
      attenuation.size() < size_t{width} * height * 4 || light.size() < 64) {
    std::printf("missing inputs\n");
    return 2;
  }
  float to_sun[3];
  memcpy(to_sun, light.data() + 48, 12);  // DeferredLightUniforms_Direction
  // Checks until every masked draw's mask is in: the rays use the last check's TLAS.
  if (!kalm.more_surveys.empty()) kalm.CaptureMasks();
  kalm.CheckWithDraws(8, true);
  std::vector<ff7rt::capture::CheckResult>& checks = frames.checks;

  // The masked draws' masks: each cell against the spec's decode of the mip, sampled bilinearly (wrapping) at the
  // cell's centre; cells within 0.02 of one half are left out (the GPU's BC4 decode and filter differ a little).
  {
    const std::vector<uint8_t> pool = gpu.Read(manager.masks(), manager.masks()->GetDesc().Width);
    uint32_t masked_draws = 0, copied = 0;
    uint64_t cells = 0, differ = 0, near_half = 0;
    for (const ff7rt::test::FakeDraw& f : draws.draws) {
      if (!f.masked()) continue;
      ++masked_draws;
      const uint32_t slot = manager.DrawMaskSlot(ff7rt::test::FakeDraws::Section(f));
      if (slot == ~0u) continue;
      ++copied;
      const uint32_t w = f.mask_width, h = f.mask_height;
      const auto texel = [&](int x, int y) {
        return ff7rt::test::Bc4Texel(f.mask, w, static_cast<uint32_t>((x % int(w) + int(w)) % int(w)),
                                     static_cast<uint32_t>((y % int(h) + int(h)) % int(h)));
      };
      for (uint32_t y = 0; y < ff7rt::draws::kMaskGrid; ++y)
        for (uint32_t x = 0; x < ff7rt::draws::kMaskGrid; ++x) {
          const float u = (x + 0.5f) / ff7rt::draws::kMaskGrid * w - 0.5f,
                      v = (y + 0.5f) / ff7rt::draws::kMaskGrid * h - 0.5f;
          const int x0 = static_cast<int>(std::floor(u)), y0 = static_cast<int>(std::floor(v));
          const float fx = u - x0, fy = v - y0;
          const float value = (texel(x0, y0) * (1 - fx) + texel(x0 + 1, y0) * fx) * (1 - fy) +
                              (texel(x0, y0 + 1) * (1 - fx) + texel(x0 + 1, y0 + 1) * fx) * fy;
          if (std::fabs(value - 0.5f) < 0.02f) {
            ++near_half;
            continue;
          }
          const uint32_t t = y * ff7rt::draws::kMaskGrid + x;
          const size_t at = size_t{slot} * 32768 + (t >> 5) * 4;
          uint32_t word = 0;
          memcpy(&word, pool.data() + at, 4);
          ++cells;
          differ += ((word >> (t & 31)) & 1u) != (value >= 0.5f ? 1u : 0u);
        }
    }
    std::printf(
        "masked draws %u, masks copied %u: %llu cells checked, %llu differ (%llu within 0.02 of a half left "
        "out)\n",
        masked_draws, copied, static_cast<unsigned long long>(cells), static_cast<unsigned long long>(differ),
        static_cast<unsigned long long>(near_half));
    check(masked_draws == 0 || copied == masked_draws, "masked draws without their mask copied");
    check(differ <= cells / 1000, "mask cells differ from the decode: " + std::to_string(differ));
  }

  // The rays: right after the check, while its characters' BLASes are still in their quarantine.
  D3D12_DESCRIPTOR_RANGE1 range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&range)};
  for (UINT i = 1; i <= 4; ++i)
    params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, ff7rt::screen::kConstants));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));  // DETAIL's u1
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));  // DeferredLightUniforms
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "sun visibility", &error);
  if (root == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ID3D12PipelineState* pso =
      detail.empty() ? ff7rt::compute::MakePipeline(gpu.device, root, kSunVisibility, sizeof(kSunVisibility),
                                                    "sun visibility", &error)
                     : ff7rt::compute::MakePipeline(gpu.device, root, kSunVisibilityDetail,
                                                    sizeof(kSunVisibilityDetail), "sun visibility (detail)", &error);
  if (pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                   0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu);
  ID3D12Resource* out = gpu.Uav(size_t{width} * height * 4);
  ID3D12Resource* hits = gpu.Uav(detail.empty() ? 256 : size_t{width} * height * 32);
  // Biases: along the normal 2 cm + 0.002 per cm of distance, toward the sun 1 cm; hair's toward the sun only. The
  // constants as the game form packs them (screen_pass.hpp), with Out's pitch.
  ff7rt::screen::Inputs sun_constants;
  sun_constants.kind = ff7rt::screen::Kind::kSun;
  if (!(offset_scale >= 0.0f && offset_scale <= 8.0f)) return 2;
  sun_constants.normal_bias *= offset_scale;
  sun_constants.normal_scale *= offset_scale;
  sun_constants.light_bias *= offset_scale;
  sun_constants.hair_bias = hair_bias;
  ID3D12Resource* light_cb = gpu.Upload(light);
  // One ray a pixel against the last check's TLAS: per pixel 0 shadowed, 255 lit, 2 facing away (no ray), 3 the sky.
  const auto trace = [&]() {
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
      list->SetComputeRootUnorderedAccessView(8, hits->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(9, light_cb->GetGPUVirtualAddress());
      manager.AlphaLimits(sun_constants.alpha_limits);
      uint32_t constants[ff7rt::screen::kConstants];
      ff7rt::screen::PackConstants(sun_constants, constants);
      constants[4] = width;
      list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, constants, 0);
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    return gpu.ReadArray<uint32_t>(out, size_t{width} * height);
  };
  std::vector<uint32_t> ours = trace();

  // "Every effect as NVIDIA intends" (docs/plan.md, stage 6): the RR form's sun shadows, each pixel's ray at a random
  // point of the sun's disc a frame (its SourceRadius from the light's uniforms). Over 64 frames: the umbra and the lit
  // areas as the centre's ray has them (check 1: the disc's majority agrees with the centre's ray on at least 99% of
  // the pixels with a ray), the penumbra's share reported; check 2 (NVIDIA's Ray Reconstruction guide, 3.5): each
  // frame's visibility less the pixel's mean over 32 frames, on the penumbra's pixels, correlated between neighbours
  // and between a pixel's successive frames at most 0.1.
  if (!compare_only) {
    const size_t n = size_t{width} * height;
    float source_radius = 0;
    memcpy(&source_radius, light.data() + 96, 4);
    sun_constants.sun_disc = true;
    std::vector<double> mean(n, 0.0);
    std::vector<std::vector<uint8_t>> disc_frames;
    for (uint32_t f = 0; f < 64; ++f) {
      sun_constants.sun_frame = 900 + f;
      const std::vector<uint32_t> v = trace();
      std::vector<uint8_t> lit(n, 0);
      for (size_t i = 0; i < n; ++i) {
        lit[i] = v[i] == 255;
        mean[i] += lit[i] / 64.0;
      }
      if (f < 32) disc_frames.push_back(std::move(lit));
    }
    sun_constants.sun_disc = false;
    sun_constants.sun_frame = 0;
    size_t rays = 0, agree = 0, penumbra = 0;
    std::vector<uint8_t> soft(n, 0);
    for (size_t i = 0; i < n; ++i) {
      if (ours[i] != 255 && ours[i] != 0) continue;  // facing away or the sky: no ray
      ++rays;
      agree += (mean[i] > 0.5) == (ours[i] == 255);
      soft[i] = mean[i] > 0 && mean[i] < 1;
      penumbra += soft[i];
    }
    const auto corr = [&](int dx, int dy, int df) {
      double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, count = 0;
      std::vector<double> m32(n, 0.0);
      for (const auto& fr : disc_frames)
        for (size_t i = 0; i < n; ++i) m32[i] += fr[i] / static_cast<double>(disc_frames.size());
      for (size_t f = 0; f + df < disc_frames.size(); ++f)
        for (uint32_t y = 0; y + dy < height; ++y)
          for (uint32_t x = 0; x + dx < width; ++x) {
            const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
            if (!soft[a_at] || !soft[b_at]) continue;
            const double a = disc_frames[f][a_at] - m32[a_at], b = disc_frames[f + df][b_at] - m32[b_at];
            sa += a, sb += b, sab += a * b, saa += a * a, sbb += b * b, ++count;
          }
      const double ca = saa - sa * sa / count, cb = sbb - sb * sb / count;
      return count > 1 && ca > 0 && cb > 0 ? (sab - sa * sb / count) / std::sqrt(ca * cb) : 0.0;
    };
    const double right = corr(1, 0, 0), below = corr(0, 1, 0), next = corr(0, 0, 1);
    std::printf(
        "sun, the RR form (the disc's SourceRadius %.5f, %.2f degrees across): over 64 frames the disc's majority "
        "agrees with the centre's ray on %.2f%% of %zu pixels with a ray; the penumbra (partly lit) on %.2f%%; "
        "each frame's noise there correlated with the pixel to the right %.3f, below %.3f, with its next frame "
        "%.3f\n",
        source_radius, 2 * std::asin(std::min(1.0f, source_radius)) * 57.2957795, rays ? 100.0 * agree / rays : 0.0,
        rays, rays ? 100.0 * penumbra / rays : 0.0, right, below, next);
    check(source_radius > 0, "the sun's uniforms give no source radius");
    check(rays > 0 && agree >= rays * 0.99, "the RR form's sun shadows move the umbra or the lit areas");
    check(std::fabs(right) <= 0.1 && std::fabs(below) <= 0.1 && std::fabs(next) <= 0.1,
          "the RR form's sun shadows' noise is correlated across pixels or frames");
  }

  // The sun's shadow passes' casters (stage 2 build 3): a check with them too (their masked ones' masks in), traced
  // again. What only they shadow are the casters the base pass does not draw (Kalm: 54 characters and 26 props out of
  // its view); every pixel shadowed without them stays shadowed (the same characters, through the other pass's draw).
  if (!shadow_folder.empty()) {
    const std::vector<uint32_t> without = std::move(ours);
    const uint32_t without_instances = checks.empty() ? 0 : checks.back().draw_instances;
    frames.shadow_draws = &shadow_draws;
    for (int round = 0; round < 8; ++round) {
      const size_t before = frames.checks.size();
      frames.Check("a check with the shadow passes' casters");
      if (kalm.MasksIn(shadow_draws) && frames.checks.size() > before) break;
    }
    check(kalm.MasksIn(shadow_draws), "the shadow passes' masked casters without their masks");
    ours = trace();
    uint64_t newly = 0, newly_game = 0, lost = 0;
    for (size_t i = 0; i < ours.size(); ++i) {
      const bool game_shadow = attenuation[i * 4 + 2] < 128;
      if (without[i] == 255 && ours[i] == 0) {
        ++newly;
        newly_game += game_shadow;
      }
      lost += without[i] == 0 && ours[i] == 255;
    }
    const uint32_t with_instances = checks.empty() ? 0 : checks.back().draw_instances;
    std::printf(
        "the shadow passes' casters (%zu draws): the check's scene %u character and prop instances (%u "
        "without them); %llu pixels newly shadowed, %llu of them in the game's shadow too (%.2f%%); %llu "
        "shadowed before and lit now\n",
        shadow_draws.draws.size(), with_instances, without_instances, static_cast<unsigned long long>(newly),
        static_cast<unsigned long long>(newly_game), newly != 0 ? 100.0 * newly_game / newly : 0.0,
        static_cast<unsigned long long>(lost));
    check(newly != 0, "the shadow passes' casters shadow no pixel");
    check(newly_game * 100 >= newly * 95,
          "of the pixels the shadow passes' casters shadow, too many are lit in the "
          "game: " +
              std::to_string(newly - newly_game) + " of " + std::to_string(newly));
    check(lost == 0, "pixels shadowed without the shadow passes' casters and lit with them: " + std::to_string(lost));
    // Build 51: a prop the base pass and the cascades both draw is placed once (scene_gather.hlsl leaves the copies
    // out).
    const ff7rt::test::KalmScene::DrawInstanceCounts placed = kalm.CountDrawInstances(checks.back());
    std::printf("  in the check's TLAS %u of them, %u where another of the same BLAS stands\n", placed.active,
                placed.stacked);
    check(placed.active != 0 && placed.stacked == 0,
          "copies of an instance in the check's scene: " + std::to_string(placed.stacked));
    // What they change against the game's shadows (pixels facing the sun).
    uint64_t missed[2] = {}, false_shadows[2] = {};
    for (size_t i = 0; i < ours.size(); ++i) {
      const bool lit = attenuation[i * 4 + 2] >= 128;
      const uint32_t v[2] = {without[i], ours[i]};
      for (int k = 0; k < 2; ++k) {
        missed[k] += v[k] == 255 && !lit;
        false_shadows[k] += v[k] == 0 && lit;
      }
    }
    std::printf(
        "  with them: the game's shadows we lack %llu (%llu without), our shadows the game lights %llu (%llu "
        "without)\n",
        static_cast<unsigned long long>(missed[1]), static_cast<unsigned long long>(missed[0]),
        static_cast<unsigned long long>(false_shadows[1]), static_cast<unsigned long long>(false_shadows[0]));
    // The rest of the test as before, with the base pass's draws only (its frames and views by themselves), from a
    // check of those again.
    ours = without;
    frames.shadow_draws = nullptr;
    frames.Check("a check with the base pass's draws again");
  }
  if (!detail.empty()) {
    // The previous dispatch may have sampled the disc or another set of
    // casters. Pair the centre ray with the TLAS being written here.
    check(trace() == ours, "sun hit records disagree with the centre rays");
    const uint32_t environment = checks.empty() ? 0 : checks.back().instances;
    const uint32_t others = checks.empty() ? 0 : checks.back().draw_instances;
    const std::vector<uint8_t> rays = gpu.Read(hits, size_t{width} * height * 32);
    const size_t first = manager.instances_offset();
    const std::vector<uint8_t> all = gpu.Read(manager.instances(), first + size_t{environment + others} * 64);
    const std::vector<uint8_t> descs(all.begin() + static_cast<ptrdiff_t>(first), all.end());
    std::ofstream file(detail, std::ios::binary);
    const uint32_t head[4] = {width, height, environment, others};
    file.write(reinterpret_cast<const char*>(head), 16);
    file.write(reinterpret_cast<const char*>(rays.data()), rays.size());
    file.write(reinterpret_cast<const char*>(descs.data()), descs.size());
  }

  // The pass in game form (src/direct/screen_pass.cpp) against the compute form, inside a stand-in for the game's sun
  // draw.
  const std::vector<uint8_t> sun_expected = SunExpected(attenuation, ours);
  const PassTexture sun_texture = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &sun_expected};
  if (!compare_only) {
    ff7rt::screen::Inputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    in.gbuffer_a = {in.depth.ptr + increment};
    in.gbuffer_b = {in.depth.ptr + 2 * increment};
    in.view = view->GetGPUVirtualAddress();
    in.light = light_cb->GetGPUVirtualAddress();
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    manager.AlphaLimits(in.alpha_limits);
    in.normal_bias = sun_constants.normal_bias;
    in.normal_scale = sun_constants.normal_scale;
    in.light_bias = sun_constants.light_bias;
    in.hair_bias = hair_bias;
    std::string why;
    const PixelPassResult r = CheckPixelPass(gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, nullptr,
                                             sun_texture, width, height, &why);
    std::printf(
        "pass in game form: %s; texels unlike the compute form's .x and .y with the game's .z and .w %llu; "
        "the game's draw after it differs from its draw over the expected texture on %llu pixels\n",
        r.ran ? "ran" : why.c_str(), static_cast<unsigned long long>(r.differ),
        static_cast<unsigned long long>(r.draw_differs));
    check(r.ran, "the pass in game form did not run: " + why);
    check(r.differ == 0, "the pass in game form differs from the compute form (or changed the game's .z or .w)");
    check(r.draw_differs == 0, "the game's draw after our pass is not the one over the expected texture");

    // Build 2's check 2 (docs/plan.md, "Build 2 of the probes"): where our scene does not fit the view (its verdict's
    // first word not 0: the pause menu), the pass leaves the game's texture as it was.
    {
      ff7rt::screen::Inputs unfit = in;
      ID3D12Resource* verdict = gpu.Uav(ff7rt::scene_fit::BufferBytes(width, height), 1);
      unfit.fit = verdict->GetGPUVirtualAddress();
      const PassTexture unchanged = {DXGI_FORMAT_B8G8R8A8_UNORM, 4, &attenuation, &attenuation};
      std::string unfit_why;
      const PixelPassResult u = CheckPixelPass(gpu, game.arena, stand_in, unfit, depth, gbuffer, gbuffer_b, nullptr,
                                               unchanged, width, height, &unfit_why);
      verdict->Release();
      std::printf("pass in game form where our scene does not fit the view: %s; texels unlike the game's %llu\n",
                  u.ran ? "ran" : unfit_why.c_str(), static_cast<unsigned long long>(u.differ));
      check(u.ran && u.differ == 0, "where our scene does not fit the view the pass changed the game's texture");
    }

    // The same in a frame of its own, as in game: the frame's environment instances at its base pass close, its
    // characters and props at their list's close, then in a "lighting" list the frame's TLAS at the sun's draw
    // (AtLightDraw) and our pass with it.
    ff7rt::capture::ListWork sun_work;
    ff7rt::capture::Manager::SceneView scene;
    PixelPassResult framed;
    std::string framed_why;
    uint32_t framed_instances = 0;  // the frame's scene, once its list is submitted
    frames.lighting = [&]() {
      const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, frames.frame_index);
      framed = CheckPixelPass(
          gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, nullptr, sun_texture, width, height, &framed_why,
          [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs* pass_in) {
            if (!manager.AtLightDraw(list, &sun_work, in.view, key, &scene, &framed_why)) return false;
            pass_in->TakeScene(scene);
            return true;
          },
          [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs*) {
            manager.AtPassDone(list, &sun_work);
            manager.AtClose(list, &sun_work);
            manager.AtExecute(gpu.queue(), &sun_work);  // as the list is submitted: its scene's characters chosen
            return true;
          });
      framed_instances = framed.ran ? manager.SceneInstances(key) : 0;
    };
    frames.Run();
    frames.lighting = nullptr;
    for (int i = 0; i < 4; ++i) frames.Run();  // the timings read back
    const ff7rt::capture::Manager::Stats st = manager.stats();
    std::printf(
        "pass in a frame of its own: %s; the frame's TLAS %u instances; texels unlike the compute form's %llu; "
        "the game's draw after it differs on %llu pixels\n",
        framed.ran ? "ran" : framed_why.c_str(), framed_instances, static_cast<unsigned long long>(framed.differ),
        static_cast<unsigned long long>(framed.draw_differs));
    // (Its own line: how many frames ran so far follows the readbacks' timing.)
    std::printf(
        "  over the whole run: sections built %llu, refit %llu, kept %llu, waiting %llu; environment instances "
        "%llu, TLASes %llu; GPU: characters and props %.3f ms, scene %.3f ms, sun pass %.3f ms\n",
        static_cast<unsigned long long>(st.sections_built), static_cast<unsigned long long>(st.sections_refit),
        static_cast<unsigned long long>(st.sections_kept), static_cast<unsigned long long>(st.sections_waiting),
        static_cast<unsigned long long>(st.scene_environments), static_cast<unsigned long long>(st.scene_tlases),
        st.gpu_ns[ff7rt::capture::Manager::kDraws] / 1e6, st.gpu_ns[ff7rt::capture::Manager::kScene] / 1e6,
        st.gpu_ns[ff7rt::capture::Manager::kSunPass] / 1e6);
    check(framed.ran, "the pass in a frame of its own did not run: " + framed_why);
    check(framed.differ == 0, "the frame's TLAS gives other shadows than the check's (or the game's .z or .w changed)");
    check(framed.draw_differs == 0, "the game's state after the framed pass");
    check(st.sections_refit != 0, "no character was refit");
    kalm.CheckBatches();
    check(st.gpu_ns[ff7rt::capture::Manager::kSunPass] != 0 && st.gpu_ns[ff7rt::capture::Manager::kScene] != 0,
          "the scene's or the pass's timings were not read back");

    // Frames and views by the View's contents (docs/plan.md, "Stage 2 in game"), in lists as Unreal records them.
    {
      struct Recorded {
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        ff7rt::capture::ListWork work;
        // At its close (its submission clears the work): its serial when its draws were kept for its view's batch,
        // else its own block of the draw ring.
        uint64_t kept = 0;
        ff7rt::capture::Manager::ListBlock own;
        void Closed() {
          kept = work.kept_serial;
          own = {work.draw_first, work.draw_count};
        }
      };
      std::vector<Recorded*> recorded;  // submitted: released at the next present, once the GPU is done
      struct ViewOf {
        ID3D12Resource* buffer;
        const std::vector<uint8_t>* bytes;
      };
      const ViewOf view_a = {view, &view_bytes};
      // A second view (as a scene capture draws one), its View 10 m off (PreViewTranslation).
      std::vector<uint8_t> b_bytes = ff7rt::test::ReadFile(std::filesystem::path(argv[4]) / "view.bin");
      {
        float t[3];
        memcpy(t, b_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
        t[0] += 1000.0f;
        memcpy(b_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, t, 12);
      }
      ID3D12Resource* b_view = gpu.Upload(b_bytes);
      const ViewOf view_b = {b_view, &b_bytes};
      // A list of frame `view_frame` in view `v`: its base pass when `base`, then `count` draws from draw `first` on
      // drawn in that view, then the first `others` draws drawn in view `o` (left out: a list is a pass of one view).
      const auto record = [&](bool base, size_t count, uint32_t view_frame, Recorded* r, ViewOf v, size_t others = 0,
                              ViewOf o = {}, size_t first = 0) {
        gpu.NewList(&r->allocator, &r->list);
        r->list->SetDescriptorHeaps(1, &game.heap);
        ff7rt::capture::DepthInfo d_info = frames.depth_info;
        d_info.view = v.buffer->GetGPUVirtualAddress();
        d_info.view_frame = view_frame;
        d_info.view_key = ff7rt::test::FakeViewKey(*v.bytes, view_frame);
        if (base) manager.AtBaseDispatch(&r->work, game.bindings[kB], game.heap, d_info);
        const auto draw = [&](size_t i, ViewOf in_view) {
          ff7rt::capture::DrawRecord d = draws.Record(draws.draws[i]);
          if (in_view.buffer != view) d.view = in_view.buffer->GetGPUVirtualAddress();  // (view A: the draws' own)
          d.view_frame = view_frame;
          d.view_key = ff7rt::test::FakeViewKey(*in_view.bytes, view_frame);
          manager.AtDraw(&r->work, d);
        };
        for (size_t i = first; i < draws.draws.size() && i - first < count; ++i) draw(i, v);
        for (size_t i = 0; i < draws.draws.size() && i < others; ++i) draw(i, o);
        manager.AtClose(r->list, &r->work);
        r->Closed();
        r->list->Close();
      };
      // A list's character and prop instances, a block of the draw ring: placed at its close (a list of a view whose
      // scene is recorded: the fallback) or by its view's batch (build 3 (5b), at the sun's draw); count 0 until then.
      const auto placed = [&](const Recorded& r) { return r.kept != 0 ? manager.KeptBlock(r.kept) : r.own; };
      // Submitted together, in one ExecuteCommandLists.
      const auto submit = [&](std::initializer_list<Recorded*> rs) {
        std::vector<ID3D12CommandList*> lists;
        for (Recorded* r : rs) {
          manager.AtExecute(gpu.queue(), &r->work);
          lists.push_back(r->list);
          recorded.push_back(r);
        }
        gpu.queue()->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
      };
      uint32_t instances[2] = {};
      uint64_t differ[2] = {};
      bool ran[2] = {};
      std::vector<uint8_t> sun_after[2];  // the sun's texture after our pass
      std::string frames_why;
      // A lighting list with the sun's draw for frame `view_frame` of view A: the pass against the compute form, and
      // its scene's instances once the list is submitted. `between`, when given, runs after the lighting is recorded
      // and before it is submitted (lists the game submits then).
      const auto light_frame = [&](int i, uint32_t view_frame, const std::function<void()>& between = nullptr) {
        ff7rt::capture::ListWork w;
        ff7rt::capture::Manager::SceneView sv;
        const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, view_frame);
        const PixelPassResult r = CheckPixelPass(
            gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, nullptr, sun_texture, width, height, &frames_why,
            [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs* pass_in) {
              if (!manager.AtLightDraw(list, &w, in.view, key, &sv, &frames_why)) return false;
              pass_in->TakeScene(sv);
              return true;
            },
            [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs*) {
              manager.AtPassDone(list, &w);
              manager.AtClose(list, &w);
              if (between) between();
              manager.AtExecute(gpu.queue(), &w);  // as the list is submitted: its scene's characters chosen
              return true;
            });
        ran[i] = r.ran;
        differ[i] = r.differ + r.draw_differs;
        sun_after[i] = r.after;
        instances[i] = r.ran ? manager.SceneInstances(key) : 0;
      };
      // A lighting list with only the scene (any view): its instances once submitted, ~0 when it has none. `between`,
      // when given, runs after the list is recorded and before it is submitted.
      std::vector<std::unique_ptr<Recorded>> made;  // scene_only's
      const auto scene_only = [&](ID3D12Resource* sun_view, uint64_t key,
                                  const std::function<void()>& between = nullptr) {
        made.push_back(std::make_unique<Recorded>());
        Recorded* r = made.back().get();
        gpu.NewList(&r->allocator, &r->list);
        r->list->SetDescriptorHeaps(1, &game.heap);  // the game's heap, bound as in its lighting list
        ff7rt::capture::Manager::SceneView sv;
        const bool built =
            manager.AtLightDraw(r->list, &r->work, sun_view->GetGPUVirtualAddress(), key, &sv, &frames_why);
        manager.AtPassDone(r->list, &r->work);
        manager.AtClose(r->list, &r->work);
        r->list->Close();
        if (between) between();
        submit({r});
        return built ? manager.SceneInstances(key) : ~0u;
      };
      const auto present = [&]() {
        frames.Present();
        for (Recorded* r : recorded) {
          r->list->Release();
          r->allocator->Release();
          r->list = nullptr;
          r->allocator = nullptr;
        }
        recorded.clear();
      };
      const auto generated = [&]() { manager.AtPresent(); };  // a generated frame's present: no game frame
      const auto stats = [&]() { return manager.stats(); };
      const uint32_t environment = checks.empty() ? 0 : checks.back().instances;
      // A frame's scene in these scenarios (the base pass's draws only, and no check: the sections that cast nothing
      // in the game are left out, build 3): the environment and the casting draws' instances, from one list (build 3
      // (5d): a character's sections one instance, FakeDraws::BatchInstances).
      const auto batch_instances = [&](const std::vector<std::pair<size_t, size_t>>& lists, bool noncasters) {
        return draws.BatchInstances(lists, noncasters);
      };
      const uint32_t casting = draws.BatchInstances(false), all = draws.BatchInstances(true);
      const uint32_t a_frame = environment + casting;
      const uint32_t a_check_frame = environment + all;  // a frame recorded while a check is wanted: every draw

      // 1. Frames that overlap, as Unreal's worker threads record them: frame F's list closes, then frame F+1's
      // character list closes before F's lighting is recorded and F is presented. F's scene must hold F's characters
      // and props only (F+1's list is not submitted yet), and F+1's scene its own, from the list closed early, once it
      // is submitted. Presents of generated frames come in between (with frame generation ReShade sees every shown
      // frame); F+1's two lists go in one ExecuteCommandLists (no buffer state of ours may carry from one to the next:
      // GPU-based validation checks that); and a check sampled in F's list traces F's scene, the TLAS the pass traces,
      // with the same numbers as the last check, which built its own. F's scene has every draw, the sections that cast
      // nothing in the game too (its batch comes while the check is wanted); F+1's the casters only, as any frame's
      // (its batch, build 3 (5b), comes after F's check was traced; before it, F+1's list took them all at its close).
      {
        const ff7rt::capture::CheckResult own = checks.empty() ? ff7rt::capture::CheckResult{} : checks.back();
        const ff7rt::capture::Manager::Stats before = stats();
        manager.RequestCheck();
        generated();  // the manager's wants follow at a present: a check samples a frame begun after its request
        Recorded a, b, c;
        const uint32_t f0 = frames.game_frame + 1;  // two past the newest frame submitted (check_first_frame_)
        frames.game_frame += 3;
        record(true, ~size_t{0}, f0, &a, view_a);       // frame F: its base pass (the check's sample), characters
        record(false, ~size_t{0}, f0 + 1, &b, view_a);  // frame F+1's characters and props, closed early
        submit({&a});
        generated();         // a generated frame's present before F's lighting
        light_frame(0, f0);  // F's lighting
        present();
        generated();
        record(true, 0, f0 + 1, &c, view_a);  // frame F+1's base pass
        submit({&c, &b});
        light_frame(1, f0 + 1);  // F+1's lighting
        present();
        for (int i = 0; i < 4; ++i) frames.Run();  // the check read back
        const ff7rt::capture::Manager::Stats after = stats();
        const uint64_t late = after.late_draw_lists - before.late_draw_lists;
        const ff7rt::capture::CheckResult traced = checks.empty() ? ff7rt::capture::CheckResult{} : checks.back();
        std::printf(
            "overlapping frames: frame F's scene %u instances (a check's frame: %u), F+1's %u (a frame's: %u); "
            "they differ from the compute form on %llu and %llu pixels; lists submitted after their view's "
            "scene %llu; the check of F against its scene: within 1%% %u, farther %u, nearer %u (the last check, "
            "against its own scene: %u, %u, %u)\n",
            instances[0], a_check_frame, instances[1], a_frame, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(differ[1]), static_cast<unsigned long long>(late), traced.within,
            traced.farther, traced.nearer, own.within, own.farther, own.nearer);
        check(ran[0] && ran[1], "overlapping frames: a pass did not run: " + frames_why);
        check(instances[0] == a_check_frame && instances[1] == a_frame,
              "overlapping frames: a frame's scene holds another frame's characters, or misses its own");
        check(differ[0] == 0 && differ[1] == 0, "overlapping frames: the shadows differ");
        check(late == 0, "overlapping frames: lists counted late");
        check(
            after.checks_sun_scene == before.checks_sun_scene + 1 && after.checks_own_scene == before.checks_own_scene,
            "overlapping frames: the check did not trace F's scene");
        check(traced.samples == own.samples && traced.within == own.within && traced.farther == own.farther &&
                  traced.nearer == own.nearer && traced.sky_both == own.sky_both &&
                  traced.instances + traced.draw_instances == a_check_frame,
              "overlapping frames: the check against F's scene differs from the last one against its own");
      }

      // 2. A second view in a frame (as a scene capture draws one), its View 10 m off (PreViewTranslation): its lists'
      // characters and props go into its own scene only, and a draw of it in a list of the first view is left out.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f2 = frames.game_frame++;
        Recorded a, b;
        record(true, ~size_t{0}, f2, &a, view_a, 1, view_b);  // view A's list, with one draw of view B in it
        record(false, 10, f2, &b, view_b);                    // view B's list: ten draws
        submit({&a, &b});
        light_frame(0, f2);
        const uint32_t in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f2));
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const uint32_t b_placed = placed(b).count;
        std::printf(
            "a second view: view A's scene %u instances (a frame's %u), view B's %u (the environment %u and the "
            "%u instances of its ten draws); draws of another view than their list's %llu\n",
            instances[0], a_frame, in_b, environment, b_placed,
            static_cast<unsigned long long>(after.draws_other_view - before.draws_other_view));
        check(ran[0] && differ[0] == 0 && instances[0] == a_frame,
              "a second view: view A's scene or shadows changed: " + frames_why);
        check(b_placed != 0 && in_b == environment + b_placed, "a second view: view B's scene is not its own");
        check(after.draws_other_view == before.draws_other_view + 1,
              "a second view: the draw of view B in view A's list");
      }

      // 3. Sections new to the scene (dropped while not drawn, built anew) while frames overlap, as in 1: frame F+1's
      // character list closes first, then F's. Since build 3 (5b) a list only keeps its draws at its close, so nothing
      // is built there and no list of the view waits for another's builds: F's batch at its sun's draw builds them (the
      // frame's budget of builds) and F's scene has them, F+1's batch builds the rest. (Before it, F+1's list built
      // them at its close and F's, which runs before it on the GPU, had to leave them out.) What still races is a
      // second view's lighting (a scene capture's) recorded after F's sun's draw and submitted before F's lighting
      // list: it runs first on the GPU, so its batch may not place or refit a section F's batch builds, and with no
      // BLAS before of a new one it leaves each of them out.
      {
        frames.draws = false;
        for (int i = 0; i < 160; ++i) frames.Run();  // not drawn for kSectionUnseenFrames and a sweep after: dropped
        frames.draws = true;
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f3 = frames.game_frame;
        frames.game_frame += 2;
        Recorded a, b, c, d;
        record(false, ~size_t{0}, f3 + 1, &b, view_a);  // F+1's characters and props, closed first
        record(true, ~size_t{0}, f3, &a, view_a);       // F's base pass, characters and props
        record(false, ~size_t{0}, f3, &d, view_b);      // F's second view's characters and props
        const ff7rt::capture::Manager::Stats closed = stats();
        submit({&a, &d});
        ff7rt::capture::Manager::Stats f_batch, b_batch;  // once F's batch is recorded, once the second view's is
        uint32_t in_b = 0;
        const uint32_t in_f = scene_only(view, ff7rt::test::FakeViewKey(view_bytes, f3), [&]() {
          f_batch = stats();
          in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f3));  // submitted first
          b_batch = stats();
        });
        present();
        record(true, 0, f3 + 1, &c, view_a);
        submit({&c, &b});
        const uint32_t in_f1 = scene_only(view, ff7rt::test::FakeViewKey(view_bytes, f3 + 1));
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const uint64_t at_close = closed.sections_built - before.sections_built;
        const uint64_t f_built = f_batch.sections_built - closed.sections_built;
        const uint64_t f_taken = f_batch.draws - closed.draws;  // the draws F's batch placed
        const uint64_t b_waited = b_batch.sections_pending - f_batch.sections_pending;
        const uint64_t a_waited = after.sections_pending - before.sections_pending - b_waited;
        const uint32_t a_placed = placed(a).count, b_placed = placed(b).count, d_placed = placed(d).count;
        std::printf(
            "a later frame's list closed first, with sections new to the scene: built at the lists' closes %llu, "
            "by F's batch %llu (%u instances), by F+1's %llu (%u); the second view's batch, run before F's on the "
            "GPU, waited for %llu sections of the %llu draws F's batch placed and placed %u instances; view A's "
            "lists waited for %llu; F's scene %u instances, the second view's %u, F+1's %u (the environment %u, "
            "a frame's %u)\n",
            static_cast<unsigned long long>(at_close), static_cast<unsigned long long>(f_built), a_placed,
            static_cast<unsigned long long>(after.sections_built - b_batch.sections_built), b_placed,
            static_cast<unsigned long long>(b_waited), static_cast<unsigned long long>(f_taken), d_placed,
            static_cast<unsigned long long>(a_waited), in_f, in_b, in_f1, environment, a_frame);
        check(at_close == 0 && f_built != 0 && a_waited == 0,
              "a later frame's BLAS builds: built at a list's close, or a list of view A waited for another's builds");
        check(b_waited == f_taken && d_placed == 0 && in_b == environment,
              "a later frame's BLAS builds: the second view's batch took a section F's batch builds after it");
        check(a_placed != 0 && in_f == environment + a_placed && in_f1 == environment + b_placed && in_f1 == a_frame,
              "a later frame's BLAS builds: a scene misses the sections its batch built");
        for (int i = 0; i < 8; ++i) frames.Run();  // everything built again
      }

      // 4. Sections built AGAIN (each character every 64 frames) while frames overlap, as in 3: F's batch rebuilds the
      // due ones and F+1's batch refits the new BLASes, so both scenes have every character with the same shadows, and
      // no list of the view keeps to a BLAS before or leaves one out. (Before build 3 (5b) F+1's early list rebuilt
      // them and F's kept to the BLAS before; session 14: 19-148 sections a window were left out until it did.) The
      // second view's batch, recorded after F's sun's draw and run before it on the GPU, refits each of them from the
      // BLAS before, so its scene has every character too. Frames until F's batch rebuilds one.
      {
        bool seen = false;
        for (int attempt = 0; attempt < 80 && !seen; ++attempt) {
          const ff7rt::capture::Manager::Stats before = stats();
          const uint32_t f4 = frames.game_frame;
          frames.game_frame += 2;
          Recorded a, b, c, d;
          record(false, ~size_t{0}, f4 + 1, &b, view_a);  // F+1's characters and props, closed first
          record(true, ~size_t{0}, f4, &a, view_a);       // F's
          record(false, ~size_t{0}, f4, &d, view_b);      // F's second view's
          const ff7rt::capture::Manager::Stats closed = stats();
          submit({&a, &d});
          ff7rt::capture::Manager::Stats f_batch, b_batch;
          uint32_t in_b = 0;
          light_frame(0, f4, [&]() {  // F's batch rebuilds the due ones
            f_batch = stats();
            in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f4));  // submitted first
            b_batch = stats();
          });
          present();
          record(true, 0, f4 + 1, &c, view_a);
          submit({&c, &b});
          light_frame(1, f4 + 1);
          present();
          const ff7rt::capture::Manager::Stats after = stats();
          const uint64_t rebuilt = f_batch.sections_built - closed.sections_built;
          if (rebuilt == 0) continue;
          seen = true;
          const uint64_t at_close = closed.sections_built - before.sections_built;
          const uint64_t b_prior = b_batch.sections_prior - f_batch.sections_prior;
          const uint64_t b_left_out = b_batch.sections_pending - f_batch.sections_pending;
          const uint64_t a_prior = after.sections_prior - before.sections_prior - b_prior;
          const uint64_t a_left_out = after.sections_pending - before.sections_pending - b_left_out;
          const uint32_t frame_draws = a_frame - environment;
          const uint32_t a_placed = placed(a).count, b_placed = placed(b).count, d_placed = placed(d).count;
          std::printf(
              "a later frame's rebuilds: F's batch built %llu sections again (after %d frames), %llu at the "
              "lists' closes; view A's lists took the BLAS before for %llu, left out %llu; the second view's "
              "batch took the BLAS before for %llu, left out %llu; placed F %u, F+1 %u, the second view %u "
              "instances (a frame's %u); F's scene %u instances, F+1's %u, the second view's %u; they differ "
              "from the compute form on %llu and %llu pixels\n",
              static_cast<unsigned long long>(rebuilt), attempt + 1, static_cast<unsigned long long>(at_close),
              static_cast<unsigned long long>(a_prior), static_cast<unsigned long long>(a_left_out),
              static_cast<unsigned long long>(b_prior), static_cast<unsigned long long>(b_left_out), a_placed, b_placed,
              d_placed, frame_draws, instances[0], instances[1], in_b, static_cast<unsigned long long>(differ[0]),
              static_cast<unsigned long long>(differ[1]));
          check(at_close == 0 && a_prior == 0 && a_left_out == 0,
                "a later frame's rebuilds: a list of view A kept to a BLAS before or left a section out");
          check(
              b_prior == rebuilt && b_left_out == 0,
              "a later frame's rebuilds: the second view's batch did not keep to the BLAS before for every section F's "
              "batch built again");
          check(a_placed == frame_draws && b_placed == frame_draws && d_placed == frame_draws && in_b == a_frame &&
                    instances[0] == framed_instances && instances[1] == framed_instances,
                "a later frame's rebuilds: a scene misses a section");
          check(ran[0] && ran[1] && differ[0] == 0 && differ[1] == 0,
                "a later frame's rebuilds: the shadows differ: " + frames_why);
        }
        check(seen, "a later frame's rebuilds: no section was due in 80 frames");
      }

      // Whether the log notes a late list since the last Report.
      const auto late_noted = [&]() {
        bool noted = false;
        for (const std::string& line : manager.Report()) noted = noted || line.find("Late list:") != std::string::npos;
        return noted;
      };

      // 5. A frame whose sun's draw, and with it the scene, is recorded before its character and prop list is
      // submitted (session 15's late lists: in menus, while loading, at moments while walking): that list runs before
      // the lighting on the queue, and the scene takes its characters and props when the lighting is submitted (build
      // 3 (2)), so it has them all, with the same shadows, and nothing is late.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();  // the notes so far
        const uint32_t f5 = frames.game_frame++;
        Recorded a, b;
        record(true, 0, f5, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f5, &b, view_a);  // F's characters and props, closed but not yet submitted
        submit({&a});
        light_frame(0, f5, [&]() { submit({&b}); });  // F's lighting recorded, its characters' list submitted, then it
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t b_placed = placed(b).count;
        std::printf(
            "a frame's lighting recorded before its characters' list is submitted: the scene %u instances "
            "(a frame's %u; the list placed %u); it differs from the compute form on %llu pixels; lists counted "
            "late %llu, noted: %s\n",
            instances[0], a_frame, b_placed, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists), noted ? "yes" : "no");
        check(ran[0] && b_placed == a_frame - environment && instances[0] == a_frame && differ[0] == 0,
              "a frame's lighting recorded first: its scene misses the characters' list submitted before it: " +
                  frames_why);
        check(after.late_draw_lists == before.late_draw_lists && !noted,
              "a frame's lighting recorded first: its characters' list counted late");
      }

      // 6. A frame's character and prop list closed and submitted after its lighting (its scene's characters already
      // chosen): closed after the sun's draw, it is processed in itself (the fallback of build 3 (5b)); it runs after
      // the lighting on the queue, so it is left out of the scene, counted late and noted.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f6 = frames.game_frame++;
        Recorded a, b;
        record(true, 0, f6, &a, view_a);  // F's base pass, no characters
        submit({&a});
        light_frame(0, f6);                         // F's lighting, no characters submitted yet
        record(false, ~size_t{0}, f6, &b, view_a);  // F's characters and props, after it
        submit({&b});
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t b_placed = placed(b).count;
        std::printf(
            "a frame's characters submitted after its lighting: the scene %u instances (the environment %u); "
            "the list placed %u in itself (%llu), lists counted late %llu, noted: %s\n",
            instances[0], environment, b_placed,
            static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place),
            static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists), noted ? "yes" : "no");
        check(ran[0] && instances[0] == environment && b_placed == a_frame - environment &&
                  after.draw_lists_in_place == before.draw_lists_in_place + 1 &&
                  after.late_draw_lists == before.late_draw_lists + 1 && noted,
              "a frame's characters submitted after its lighting: not left out, counted late and noted");
      }

      // 7. The gather itself (scene_gather.hlsl): a frame's view with two character and prop lists, both submitted
      // before its lighting. The scene's character and prop slots hold the two lists' blocks of the draw ring byte for
      // byte, in the batch's order (the lists'), and every slot after them an inactive instance (all zeros). (The
      // scenarios above compare our pass with the compute form, which traces a scene gathered the same way.)
      {
        const uint32_t f7 = frames.game_frame++;
        Recorded a, b;
        record(true, 20, f7, &a, view_a);           // F's base pass and its first 20 draws
        record(false, ~size_t{0}, f7, &b, view_a);  // all its draws: the characters a took are left out
        submit({&a, &b});
        light_frame(0, f7);
        present();
        ff7rt::capture::Manager::SceneCounts sc;
        const bool found = manager.SceneOf(ff7rt::test::FakeViewKey(view_bytes, f7), &sc);
        constexpr uint32_t kSlots = ff7rt::capture::Manager::kSceneDrawSlots;
        const size_t at = (size_t{sc.first} + sc.environment) * 64;
        const ff7rt::capture::Manager::ListBlock pa = placed(a), pb = placed(b);
        const std::vector<uint8_t> slots = gpu.Read(manager.instances(), at + size_t{kSlots} * 64);
        const std::vector<uint8_t> ring =
            gpu.Read(manager.draw_ring(), size_t{std::max(pa.first + pa.count, pb.first + pb.count)} * 64);
        size_t unlike = 0, not_inactive = 0;
        const auto compare = [&](uint32_t slot, const ff7rt::capture::Manager::ListBlock& block) {
          for (uint32_t i = 0; i < block.count; ++i)
            unlike += memcmp(slots.data() + at + (size_t{slot} + i) * 64, ring.data() + (size_t{block.first} + i) * 64,
                             64) != 0;
        };
        compare(0, pa);
        compare(pa.count, pb);
        for (uint32_t i = pa.count + pb.count; i < kSlots; ++i) {
          const uint8_t* d = slots.data() + at + size_t{i} * 64;
          not_inactive += std::any_of(d, d + 64, [](uint8_t x) { return x != 0; });
        }
        std::printf(
            "the gather: a frame's two lists placed %u and %u instances, its scene holds %u in its %u character "
            "and prop slots; %zu of them unlike their list's in the draw ring, %zu slots after them not "
            "inactive\n",
            pa.count, pb.count, sc.draws, kSlots, unlike, not_inactive);
        check(found && ran[0] && pa.count != 0 && pb.count != 0 && sc.draws == pa.count + pb.count && unlike == 0 &&
                  not_inactive == 0,
              "the gather: the scene's character and prop slots are not the lists' blocks, then inactive");
      }

      // 8. A list of a frame's view closed after its sun's draw (the scene and the frame's batch recorded) but
      // submitted before the lighting, as a worker thread's list can be: processed in itself (the fallback of build 3
      // (5b), its own block of the draw ring), it runs before the lighting on the queue, and the scene takes its block
      // when the lighting is submitted. Its characters already in the batch are left out (taken there), its props
      // placed again.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f8 = frames.game_frame++;
        Recorded a, b;
        record(true, 20, f8, &a, view_a);  // F's base pass and its first 20 draws: kept for the batch
        submit({&a});
        light_frame(0, f8, [&]() {
          record(false, ~size_t{0}, f8, &b, view_a);  // all its draws, closed after the sun's draw
          submit({&b});
        });
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t a_placed = placed(a).count, b_placed = placed(b).count;
        std::printf(
            "a list closed after its frame's sun's draw and submitted before the lighting: batches at the sun's "
            "draw %llu, lists processed in themselves %llu; the batch placed %u instances, the list %u; the "
            "scene %u (the environment %u); it differs from the compute form on %llu pixels; lists counted late "
            "%llu, noted: %s\n",
            static_cast<unsigned long long>(after.batches_sun - before.batches_sun),
            static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place), a_placed, b_placed,
            instances[0], environment, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists), noted ? "yes" : "no");
        check(
            after.batches_sun == before.batches_sun + 1 && after.draw_lists_in_place == before.draw_lists_in_place + 1,
            "a list closed after the sun's draw: not processed in itself after the frame's batch");
        check(ran[0] && a_placed != 0 && b_placed != 0 && instances[0] == environment + a_placed + b_placed &&
                  differ[0] == 0,
              "a list closed after the sun's draw: the scene misses its block, or the shadows differ: " + frames_why);
        check(after.late_draw_lists == before.late_draw_lists && !noted,
              "a list closed after the sun's draw: counted late");
      }

      // 9. A frame's characters and props in two lists closed before its sun's draw, the first submitted only after the
      // lighting, the second before it: the batch at the sun's draw takes both (when a list will be submitted is not
      // known then), each character from the second (a list submitted already runs before the lighting), and the
      // first's block never joins the scene: the scene has the frame's characters and props once, from the second, and
      // the first is counted late and noted.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f9 = frames.game_frame++;
        Recorded a, x, y;
        record(true, 0, f9, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f9, &x, view_a);  // F's characters and props, submitted after the lighting
        record(false, ~size_t{0}, f9, &y, view_a);  // again (as a shadow pass draws them), submitted before it
        submit({&a, &y});
        light_frame(0, f9);
        submit({&x});
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t x_placed = placed(x).count, y_placed = placed(y).count;
        std::printf(
            "a frame's characters in a list submitted after the lighting and in one submitted before it: the "
            "batch placed %u and %u instances; the scene %u (a frame's %u); it differs from the compute form on "
            "%llu pixels; lists counted late %llu, noted: %s\n",
            x_placed, y_placed, instances[0], a_frame, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists), noted ? "yes" : "no");
        check(ran[0] && x_placed != 0 && y_placed == a_frame - environment && instances[0] == a_frame && differ[0] == 0,
              "lists closed before the sun's draw: the scene does not have the frame's characters once, from the list "
              "submitted before the lighting: " +
                  frames_why);
        check(after.late_draw_lists == before.late_draw_lists + 1 && noted,
              "lists closed before the sun's draw: the one submitted after the lighting not counted late and noted");
      }

      // 10. A frame's characters and props in 16 lists (consecutive shares of its draws, as Unreal's worker threads
      // record a pass in several lists), each closed and submitted before the lighting: one batch at the sun's draw
      // takes them all (build 3 (5a): a list's work cost about 0.1 ms of GPU time each), a block per list, consecutive
      // and in the lists' order, and the scene and the shadows are one list's.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f10 = frames.game_frame++;
        constexpr size_t kLists = 16;
        std::vector<Recorded> shares(kLists);
        Recorded a;
        record(true, 0, f10, &a, view_a);
        const size_t n = draws.draws.size();
        for (size_t k = 0; k < kLists; ++k)
          record(false, n * (k + 1) / kLists - n * k / kLists, f10, &shares[k], view_a, 0, {}, n * k / kLists);
        submit({&a});
        for (Recorded& share : shares) submit({&share});
        light_frame(0, f10);
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        uint32_t sum = 0, next = ~0u, blocks = 0;
        bool consecutive = true;
        for (const Recorded& share : shares) {
          const ff7rt::capture::Manager::ListBlock block = placed(share);
          if (block.count == 0) continue;
          consecutive = consecutive && (next == ~0u || block.first == next);
          next = block.first + block.count;
          sum += block.count;
          ++blocks;
        }
        std::vector<std::pair<size_t, size_t>> share_draws;
        for (size_t k = 0; k < kLists; ++k)
          share_draws.push_back({n * k / kLists, n * (k + 1) / kLists - n * k / kLists});
        const uint32_t shares_frame = environment + batch_instances(share_draws, false);
        std::printf(
            "a frame's characters and props in %zu lists: batches at the sun's draw %llu, lists processed in "
            "themselves %llu; %u blocks, %u instances (consecutive, in the lists' order: %s); the scene %u "
            "(these lists' %u, a frame's in one list %u); it differs from the compute form on %llu pixels\n",
            kLists, static_cast<unsigned long long>(after.batches_sun - before.batches_sun),
            static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place), blocks, sum,
            consecutive ? "yes" : "no", instances[0], shares_frame, a_frame,
            static_cast<unsigned long long>(differ[0]));
        check(after.batches_sun == before.batches_sun + 1 && after.draw_lists_in_place == before.draw_lists_in_place,
              "16 lists: not one batch at the sun's draw");
        check(ran[0] && blocks > 1 && consecutive && sum == shares_frame - environment &&
                  instances[0] == shares_frame && differ[0] == 0,
              "16 lists: the scene or the shadows are not one list's: " + frames_why);
      }

      // 11. The game draws with descriptors in several shader-visible heaps (docs/recon.md, "Session 18"): a frame's
      // characters and props in three lists, each list's descriptors in a heap of its own, none of them the one the
      // lighting list has bound. What the batch reads was staged at each list's close, with that list's heap bound, so
      // the scene and the shadows are one heap's, and the game's heap stays bound in the lighting list. (The batch as
      // session 18 ran it read the draws' descriptors at the sun's draw and left out every draw of another heap than
      // the lighting list's: most of the shadows were missing, and some flickered.) The bone rows of every character's
      // section are learned as its view holds them.
      {
        int heaps[3] = {};
        std::string heap_error;
        for (int& k : heaps) k = draws.AddHeap(gpu, &heap_error);
        check(heaps[0] > 0 && heaps[1] > 0 && heaps[2] > 0, "lists in three heaps: no heap: " + heap_error);
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f11 = frames.game_frame++;
        const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, f11);
        Recorded a, thirds[3];
        record(true, 0, f11, &a, view_a);
        const size_t n = draws.draws.size();
        for (int k = 0; k < 3 && heaps[k] > 0; ++k) {  // the k-th third of the draws, its descriptors in heap heaps[k]
          Recorded* third = &thirds[k];
          gpu.NewList(&third->allocator, &third->list);
          ID3D12DescriptorHeap* h = draws.HeapAt(heaps[k]);
          third->list->SetDescriptorHeaps(1, &h);
          for (size_t i = n * k / 3; i < n * (k + 1) / 3; ++i) {
            ff7rt::capture::DrawRecord d = draws.Record(draws.draws[i], heaps[k]);
            d.view_frame = f11;
            d.view_key = key;
            manager.AtDraw(&third->work, d);
          }
          manager.AtClose(third->list, &third->work);
          third->Closed();
          third->list->Close();
        }
        submit({&a});
        for (Recorded& third : thirds) submit({&third});
        light_frame(0, f11);
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        uint32_t sum = 0;
        for (const Recorded& third : thirds) sum += placed(third).count;
        uint32_t sections = 0, learned = 0;
        for (const ff7rt::test::FakeDraw& f : draws.draws) {
          if (!f.skinned()) continue;
          ++sections;
          learned += manager.BoneRowsOf(ff7rt::test::FakeDraws::Section(f)) == f.bones.size() / 4;
        }
        const size_t n_all = draws.draws.size();
        std::vector<std::pair<size_t, size_t>> third_draws;
        for (size_t k = 0; k < 3; ++k) third_draws.push_back({n_all * k / 3, n_all * (k + 1) / 3 - n_all * k / 3});
        const uint32_t thirds_frame = environment + batch_instances(third_draws, false);
        std::printf(
            "a frame's characters and props in three lists, each in a descriptor heap of its own: they "
            "placed %u instances, the scene %u (these lists' %u, a frame's in one list %u); it differs from "
            "the compute form on %llu pixels; draws staged %llu, left out unstaged %llu; bone rows as their "
            "views hold them for %u of %u character draws\n",
            sum, instances[0], thirds_frame, a_frame, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(after.draws_staged - before.draws_staged),
            static_cast<unsigned long long>(after.draws_unstaged - before.draws_unstaged), learned, sections);
        check(ran[0] && sum == thirds_frame - environment && instances[0] == thirds_frame && differ[0] == 0 &&
                  after.draws_unstaged == before.draws_unstaged,
              "lists in three heaps: the scene or the shadows are not one heap's: " + frames_why);
        check(sections != 0 && learned == sections,
              "lists in three heaps: bone rows not learned as their views hold them");
      }

      // 12. A frame's characters and props in one list closed before its sun's draw and submitted after the lighting,
      // the only list that draws them, their sections new to the scene (dropped while not drawn), and the staging ring
      // first filled with NaNs (a slot's memory may hold anything): the batch reads that list's slots before the list
      // has run. Its block is in no scene (late), and its sections must come out sound: a first build from a slot
      // without its stamp takes the bind pose (built from the NaNs, its triangles would stay inactive through every
      // refit), so the next frame, its list in order, has the compute form's shadows.
      {
        frames.draws = false;
        for (int i = 0; i < 160; ++i) frames.Run();  // not drawn for kSectionUnseenFrames and a sweep after: dropped
        frames.draws = true;
        {
          const uint64_t bytes = manager.stage_ring()->GetDesc().Width;
          ID3D12Resource* nans = gpu.Upload(std::vector<uint8_t>(static_cast<size_t>(bytes), 0xFF));
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(manager.stage_ring(), 0, nans, 0, bytes);
          });
          nans->Release();
        }
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f12 = frames.game_frame++;
        Recorded a, x;
        record(true, 0, f12, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f12, &x, view_a);  // F's characters and props: kept, staged in x
        submit({&a});
        light_frame(0, f12);  // the batch, from x's slots before x has run
        submit({&x});         // late
        present();
        const ff7rt::capture::Manager::Stats late = stats();
        const uint32_t f13 = frames.game_frame++;
        Recorded b;
        record(true, ~size_t{0}, f13, &b, view_a);  // the next frame, in order
        submit({&b});
        light_frame(1, f13);
        present();
        std::printf(
            "a late list alone with sections new to the scene, the staging filled with NaNs first: its frame's "
            "batch built %llu sections, its scene %u instances (the environment %u), lists counted late %llu; "
            "the next frame's scene %u (a frame's %u), it differs from the compute form on %llu pixels\n",
            static_cast<unsigned long long>(late.sections_built - before.sections_built), instances[0], environment,
            static_cast<unsigned long long>(late.late_draw_lists - before.late_draw_lists), instances[1], a_frame,
            static_cast<unsigned long long>(differ[1]));
        check(late.sections_built != before.sections_built && instances[0] == environment &&
                  late.late_draw_lists == before.late_draw_lists + 1,
              "a late list alone: its frame's batch built nothing, or its block was in the scene");
        check(ran[1] && instances[1] == a_frame && differ[1] == 0,
              "a late list alone: a section built from its slots before it ran is not sound: " + frames_why);
      }

      // 13. Build 42 (session 76): the skinned sections that cast nothing in the game (Kalm's faces, eyes and lashes
      // among them) wanted every frame, as the add-on wants them (SetWantNonCasterSkinned): a frame's scene holds them
      // too, an instance each, and not the props that cast nothing; the sun's rays ask for kCasters, which they lack,
      // so the shadows are the compute form's. Switched off again they age in frames, as the casters do (not in checks,
      // which may never come): dropped once not taken for kSectionUnseenFrames, and a frame's scene is the casters'
      // again.
      {
        manager.SetWantNonCasterSkinned(true);
        for (int i = 0; i < 4; ++i) frames.Run();  // built (a frame's build budget may spread them over frames)
        const uint32_t with_skinned = environment + draws.BatchInstances({{0, draws.draws.size()}}, false, true);
        const uint32_t f14 = frames.game_frame++;
        Recorded a;
        record(true, ~size_t{0}, f14, &a, view_a);
        submit({&a});
        light_frame(0, f14);
        present();
        manager.SetWantNonCasterSkinned(false);
        const ff7rt::capture::Manager::Stats before = stats();
        for (int i = 0; i < 160; ++i) frames.Run();  // not taken for kSectionUnseenFrames and a sweep after: dropped
        const ff7rt::capture::Manager::Stats after = stats();
        const uint32_t f15 = frames.game_frame++;
        Recorded b;
        record(true, ~size_t{0}, f15, &b, view_a);
        submit({&b});
        light_frame(1, f15);
        present();
        std::printf(
            "the skinned non-casters wanted every frame (build 42): the scene %u instances (a frame's with them "
            "%u, without them %u, a check's %u); it differs from the compute form on %llu pixels; switched off, "
            "sections dropped %llu, then the scene %u, differing on %llu pixels\n",
            instances[0], with_skinned, a_frame, a_check_frame, static_cast<unsigned long long>(differ[0]),
            static_cast<unsigned long long>(after.sections_dropped - before.sections_dropped), instances[1],
            static_cast<unsigned long long>(differ[1]));
        check(
            ran[0] && with_skinned > a_frame && instances[0] == with_skinned && differ[0] == 0,
            "the skinned non-casters wanted every frame: the scene misses them, or the shadows differ: " + frames_why);
        check(ran[1] && after.sections_dropped > before.sections_dropped && instances[1] == a_frame && differ[1] == 0,
              "the skinned non-casters switched off: not dropped, or the scene or the shadows differ: " + frames_why);
      }

      // 14. Build 43 (session 77): the faces cast (SetNonCasterSkinnedCast, the add-on's FaceShadows). The skinned
      // sections the game casts nothing with, taken every frame, take kCasters: the sun's rays meet them, so our
      // shadows gain the pixels they shade (Kalm's faces on themselves, necks, collars) against the compute form's,
      // which traces the game's casters alone, and lose none. Not while those sections are taken only for a check (a
      // check's frame would shadow what the next frame does not); switched off, the game's casters' shadows again.
      {
        // Shadow pixels (.x, R) gained and lost against the compute form's.
        uint32_t box[4] = {width, height, 0, 0};  // the gained pixels' box: x and y least, then most
        const auto changed = [&](const std::vector<uint8_t>& texture, uint64_t* gained, uint64_t* lost) {
          *gained = *lost = 0;
          for (size_t i = 0; i + 3 < texture.size() && i + 3 < sun_expected.size(); i += 4) {
            const bool gain = sun_expected[i + 2] == 255 && texture[i + 2] != 255;
            *gained += gain;
            *lost += sun_expected[i + 2] != 255 && texture[i + 2] == 255;
            if (!gain) continue;
            const uint32_t x = static_cast<uint32_t>(i / 4 % width), y = static_cast<uint32_t>(i / 4 / width);
            box[0] = std::min(box[0], x), box[1] = std::min(box[1], y);
            box[2] = std::max(box[2], x), box[3] = std::max(box[3], y);
          }
        };
        manager.SetNonCasterSkinnedCast(true);
        const uint32_t f16 = frames.game_frame++;  // not taken every frame: they cast nothing
        Recorded a;
        record(true, ~size_t{0}, f16, &a, view_a);
        submit({&a});
        light_frame(0, f16);
        present();
        const bool alone_ran = ran[0];
        const uint64_t alone_differ = differ[0];
        const uint32_t alone_instances = instances[0];
        manager.SetWantNonCasterSkinned(true);
        for (int i = 0; i < 4; ++i) frames.Run();  // built (a frame's build budget may spread them over frames)
        const uint32_t with_skinned = environment + draws.BatchInstances({{0, draws.draws.size()}}, false, true);
        const uint32_t f17 = frames.game_frame++;
        Recorded b;
        record(true, ~size_t{0}, f17, &b, view_a);
        submit({&b});
        light_frame(1, f17);
        present();
        uint64_t gained = 0, lost = 0;
        if (ran[1]) changed(sun_after[1], &gained, &lost);
        const bool cast_ran = ran[1];
        const uint32_t cast_instances = instances[1];
        manager.SetNonCasterSkinnedCast(false);
        const uint32_t f18 = frames.game_frame++;
        Recorded c;
        record(true, ~size_t{0}, f18, &c, view_a);
        submit({&c});
        light_frame(0, f18);
        present();
        std::printf(
            "the faces cast (build 43): taken only for checks, the scene %u instances (a frame's %u), differing "
            "from the compute form on %llu pixels; taken every frame, the scene %u (with them %u), shadow "
            "pixels gained %llu (x %u-%u, y %u-%u) and lost %llu; switched off, the scene %u, differing on %llu "
            "pixels\n",
            alone_instances, a_frame, static_cast<unsigned long long>(alone_differ), cast_instances, with_skinned,
            static_cast<unsigned long long>(gained), box[0], box[2], box[1], box[3],
            static_cast<unsigned long long>(lost), instances[0], static_cast<unsigned long long>(differ[0]));
        check(alone_ran && alone_instances == a_frame && alone_differ == 0,
              "the faces cast while taken only for checks: " + frames_why);
        check(cast_ran && cast_instances == with_skinned && gained > 0 && lost == 0,
              "the faces cast: no shadow gained, or some lost, or the scene differs: " + frames_why);
        check(ran[0] && instances[0] == with_skinned && differ[0] == 0,
              "the faces cast, switched off: the shadows are not the game's casters' again: " + frames_why);
        manager.SetWantNonCasterSkinned(false);
        for (int i = 0; i < 160; ++i) frames.Run();  // dropped again, as scenario 13 left them
      }
      b_view->Release();
    }
  }

  // Against the game's .x (byte 2 of B8G8R8A8). Where the game has a shadow within 6 pixels (a box filter of its
  // shadowed pixels, rows then columns).
  constexpr int kNear = 6;
  std::vector<uint8_t> rows(size_t{width} * height, 0), near_shadow(size_t{width} * height, 0);
  for (uint32_t y = 0; y < height; ++y) {
    int count = 0;
    const auto shadowed = [&](int x) { return attenuation[(size_t{y} * width + x) * 4 + 2] < 128 ? 1 : 0; };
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
  uint64_t facing = 0, ours_shadowed = 0, false_shadow = 0, missed = 0, both_shadowed = 0, away = 0;
  uint64_t clean = 0, clean_shadowed = 0, false_in_penumbra = 0;
  std::vector<uint8_t> picture(size_t{width} * 3 * height, 0);
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const size_t i = size_t{y} * width + x;
      const uint8_t value = attenuation[i * 4 + 2];
      const uint32_t v = ours[i];
      picture[size_t{y} * width * 3 + x] = value;
      picture[size_t{y} * width * 3 + width + x] = v == 255 ? 255 : v == 0 ? 0 : v == 2 ? 40 : 128;
      uint8_t diff = 128;  // the sky or facing away
      if (v == 2) ++away;
      if (v == 0 || v == 255) {
        ++facing;
        const bool lit = value >= 128;
        ours_shadowed += v == 0;
        false_shadow += v == 0 && lit;
        false_in_penumbra += v == 0 && lit && value < 250;
        if (value >= 250 && near_shadow[i] == 0) {
          ++clean;
          clean_shadowed += v == 0;
        }
        missed += v == 255 && !lit;
        both_shadowed += v == 0 && !lit;
        diff = v == 0 && lit ? 0 : v == 255 && !lit ? 200 : 255;  // black: ours only; light gray: the game's only
      }
      picture[size_t{y} * width * 3 + 2 * width + x] = diff;
    }
  // Per shading model (G-buffer B alpha's low four bits).
  {
    struct Counts {
      uint64_t pixels = 0, traced = 0, away = 0, ours_shadowed = 0, false_shadow = 0, clean = 0, clean_shadowed = 0;
      uint64_t away_traced = 0, away_ours_lit = 0, away_game_lit = 0, away_both_lit = 0;
      double ours_light = 0, game_light = 0;  // the shares of the sun, added up
    } per[16];
    const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint32_t v = ours[i];
        if (v == 3) continue;  // the sky
        const uint32_t model = gbuffer_b_raw[i * 4 + 3] & 15u;
        Counts& c = per[model];
        ++c.pixels;
        uint32_t packed = 0;
        memcpy(&packed, gbuffer_a_raw.data() + i * 4, 4);
        float n[3] = {(packed & 1023) / 1023.0f * 2 - 1, ((packed >> 10) & 1023) / 1023.0f * 2 - 1,
                      ((packed >> 20) & 1023) / 1023.0f * 2 - 1};
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        const float ndl = length > 0 ? (n[0] * to_sun[0] + n[1] * to_sun[1] + n[2] * to_sun[2]) / length : 0;
        const uint8_t value = attenuation[i * 4 + 2];
        const bool lit = value >= 128;
        if (v == 2) {
          ++c.away;
          continue;
        }
        ++c.traced;
        c.ours_shadowed += v == 0;
        c.false_shadow += v == 0 && lit;
        c.ours_light += v == 255 ? 1.0 : v >= 100 && v < 200 ? (v - 100) / 100.0 : 0.0;  // (the shader's ShareCode)
        c.game_light += value / 255.0;
        if (value >= 250 && near_shadow[i] == 0) {
          ++c.clean;
          c.clean_shadowed += v == 0;
        }
        if (ndl <= 0) {
          ++c.away_traced;
          c.away_ours_lit += v == 255;
          c.away_game_lit += lit;
          c.away_both_lit += v == 255 && lit;
        }
      }
    for (uint32_t m = 0; m < 16; ++m) {
      const Counts& c = per[m];
      if (c.pixels == 0) continue;
      std::printf(
          "  shading model %u: %llu pixels, %llu traced (%llu facing away, no ray); we shadow %llu, %llu of "
          "them lit in the game; fully lit in the game away from its shadows %llu, %llu of them shadowed by "
          "us",
          m, static_cast<unsigned long long>(c.pixels), static_cast<unsigned long long>(c.traced),
          static_cast<unsigned long long>(c.away), static_cast<unsigned long long>(c.ours_shadowed),
          static_cast<unsigned long long>(c.false_shadow), static_cast<unsigned long long>(c.clean),
          static_cast<unsigned long long>(c.clean_shadowed));
      if (c.away_traced != 0)
        std::printf("; traced facing away %llu: lit by us %llu, in the game %llu, both %llu",
                    static_cast<unsigned long long>(c.away_traced), static_cast<unsigned long long>(c.away_ours_lit),
                    static_cast<unsigned long long>(c.away_game_lit), static_cast<unsigned long long>(c.away_both_lit));
      std::printf("\n");
    }
    // Hair (7) shades itself by the cards the ray crosses (hair_light.hlsli), about as much in all as the game's shadow
    // map does, and skin (3) facing away is lit where the game lights it (0 of 699 before, 633 now).
    const Counts &hair = per[7], &skin = per[3];
    const double hair_pixels = static_cast<double>(std::max<uint64_t>(hair.traced, 1));
    std::printf("hair's light from the sun, of all of it: ours %.3f, the game's %.3f\n", hair.ours_light / hair_pixels,
                hair.game_light / hair_pixels);
    check(hair.pixels == 0 || std::fabs(hair.ours_light - hair.game_light) < 0.25 * hair.game_light,
          "hair's light from the sun is not near the game's");
    check(skin.away_game_lit == 0 || skin.away_both_lit * 10 >= skin.away_game_lit * 8,
          "skin facing away that the game lights, lit by us: " + std::to_string(skin.away_both_lit) + " of " +
              std::to_string(skin.away_game_lit));
  }
  const double false_rate = ours_shadowed ? double(false_shadow) / ours_shadowed : 0;
  const double clean_rate = clean ? double(clean_shadowed) / clean : 1;
  check(ours_shadowed != 0, "no pixel shadowed by our scene");
  check(clean > 100000, "too few pixels fully lit in the game away from its shadows");
  check(clean_rate <= 0.002, "where the game is fully lit away from its shadows we shadow " +
                                 std::to_string(clean_shadowed) + " of " + std::to_string(clean) + " pixels");
  check(false_rate <= 0.025, "false shadows: " + std::to_string(false_shadow) + " of our " +
                                 std::to_string(ours_shadowed) + " shadowed pixels are lit in the game");
  std::printf(
      "pixels facing the sun %llu (away %llu): we shadow %llu, %llu of them in the game's shadow too "
      "(%.2f%% lit in the game, %llu of those in its penumbra); the game's shadows we lack: %llu (our scene "
      "is part of Kalm's)\nfully lit in the game with no shadow of its own within %d pixels: %llu, of them "
      "shadowed by us %llu (%.3f%%)\n",
      static_cast<unsigned long long>(facing), static_cast<unsigned long long>(away),
      static_cast<unsigned long long>(ours_shadowed), static_cast<unsigned long long>(both_shadowed), 100 * false_rate,
      static_cast<unsigned long long>(false_in_penumbra), static_cast<unsigned long long>(missed), kNear,
      static_cast<unsigned long long>(clean), static_cast<unsigned long long>(clean_shadowed), 100 * clean_rate);
  if (!image.empty()) {
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {width * 3, height};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size());
  }

  light_cb->Release();
  hits->Release();
  out->Release();
  heap->Release();
  pso->Release();
  root->Release();
  gbuffer->Release();
  gbuffer_b->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
