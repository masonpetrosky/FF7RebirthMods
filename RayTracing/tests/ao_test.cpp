// Offline test of the ray-traced ambient occlusion (src/direct/ao.hlsl; docs/plan.md, "Stage 3", its checks and
// results) on the Kalm frame's scene (tests/kalm_scene.hpp: Kalm's groups 12-13 and its characters and props in the
// last check's TLAS), against the game's AO texture of the same frame: our AO converged against 1,024 rays a pixel; the
// masked materials' holes; no halos at silhouettes; contact with characters and props (none lost to the biases, darker
// than open ground at least as much as the game's); the AO pass in game form (src/direct/screen_pass.cpp) against the
// compute form, alone and in a frame of its own. (Until 2026-11-21 these were tests/sun_shadow_test.cpp's, with --ao.)
// ao_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> <G-buffer B raw>
//         <the game's AO, R8 raw> [--gbv] [--game-radius] [--bias-sweep] [--ao-images <prefix>] [--more <survey>]...
//         [--scratch <MB>]
//   --scratch: a small pool for the BLAS builds' scratch (KalmScene::CheckBatches).
//   The raws are tools/rdc_textures.py's mip 0 of G-buffer A (R10G10B10A2) and B (B8G8R8A8) at the sun's draw 14481,
//   and of the game's AO texture (ScreenSpaceAOTexture, R8) after its resolve.
//   --ao-images: the AO as 8-bit grayscale raws (<prefix>_reference.raw, _one.raw, _mean16.raw), tools/ao_images.py.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "ao_trace.hpp"
#include "capture/capture_manager.hpp"
#include "direct/screen_pass.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "kalm_scene.hpp"
#include "pixel_pass.hpp"
#include "textures.hpp"

namespace {

using ff7rt::test::CheckPixelPass;
using ff7rt::test::PassTexture;
using ff7rt::test::PixelPassResult;

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 8) {
    std::printf(
        "usage: ao_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw> "
        "<G-buffer B raw> <the game's AO, R8 raw> [--gbv] [--game-radius] [--bias-sweep] [--ao-images <prefix>] "
        "[--more <survey>]... [--scratch <MB>]\n");
    return 2;
  }
  bool gbv = false, bias_sweep = false;
  float radius = ff7rt::screen::kDefaultAoRadius;
  std::string ao_images;
  const std::string game_ao_path = argv[7];
  ff7rt::test::KalmScene kalm;
  for (int i = 8; i < argc; ++i) {
    if (std::string(argv[i]) == "--more" && i + 1 < argc) {
      kalm.more_surveys.emplace_back(argv[++i]);
      continue;
    }
    if (std::string(argv[i]) == "--game-radius") radius = 500.0f;
    if (std::string(argv[i]) == "--bias-sweep") bias_sweep = true;
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--ao-images" && i + 1 < argc) ao_images = argv[++i];
    if (std::string(argv[i]) == "--scratch" && i + 1 < argc) kalm.scratch_mb = std::stoul(argv[++i]);
  }

  std::string error;
  if (!kalm.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = kalm.gpu;
  ff7rt::test::FakeGame& game = kalm.game;
  ff7rt::test::Checks& check = kalm.check;
  ff7rt::capture::Manager& manager = kalm.manager;
  ff7rt::test::FakeFrames& frames = kalm.frames();
  const uint32_t width = kalm.width, height = kalm.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;
  // The stand-in light draw's four descriptors in the game's heap (CheckPixelPass).
  uint32_t stand_in = 0;
  ID3D12Resource* gbuffer =
      ff7rt::test::PixelTexture(gpu, ff7rt::test::ReadFile(argv[5]), width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b =
      ff7rt::test::PixelTexture(gpu, ff7rt::test::ReadFile(argv[6]), width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  if (gbuffer == nullptr || gbuffer_b == nullptr || !game.arena.Take(4, &stand_in)) {
    std::printf("missing inputs\n");
    return 2;
  }
  if (!kalm.more_surveys.empty()) kalm.CaptureMasks();
  kalm.CheckWithDraws(8, true);
  std::vector<ff7rt::capture::CheckResult>& checks = frames.checks;

  // The rays: right after the check, while its characters' BLASes are still in their quarantine (the AO pass's compute
  // forms, tests/ao_trace.hpp).
  ff7rt::test::AoTrace ao_pass;
  if (!ao_pass.Initialize(gpu, &error)) {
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
  const ff7rt::test::AoTrace::Scene ao_scene = {heap,
                                                heap->GetGPUDescriptorHandleForHeapStart(),
                                                manager.tlas()->GetGPUVirtualAddress(),
                                                manager.records()->GetGPUVirtualAddress(),
                                                manager.soup_uv()->GetGPUVirtualAddress(),
                                                manager.masks()->GetGPUVirtualAddress(),
                                                view->GetGPUVirtualAddress(),
                                                width,
                                                height};

  // Stage 3 (docs/plan.md): ray-traced AO through the scene, at 2 rays a pixel (one frame, and 16 frames' mean: what
  // the temporal pass converges to with a still camera) against a reference of 1,024 rays a pixel, and the game's AO
  // of the same frame. The sky (the detail form's flag: the scene depth's) is left out of the numbers.
  // Trace with the shipped offset and radius. Also exercise the game's longer radius with --game-radius.
  const bool ao_on = !game_ao_path.empty();
  const std::vector<uint8_t> game_ao_raw =
      game_ao_path.empty() ? std::vector<uint8_t>() : ff7rt::test::ReadFile(game_ao_path);
  // `rays` a pixel from frame `frame`'s start of the sequence; `opaque`: every masked triangle opaque (the alpha
  // test's limits 0 keep every candidate); `detail_out`: the detail form (ao.hlsl's SurfaceDetail into it, 16 bytes a
  // pixel), `first_draw` the TLAS's first character or prop instance; `bias_scale`: the biases times that.
  const auto ao_trace = [&](uint32_t rays, uint32_t frame, bool opaque = false, ID3D12Resource* detail_out = nullptr,
                            uint32_t first_draw = 0, float bias_scale = 1.0f, bool white = false) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      ff7rt::screen::Inputs ao;
      ao.kind = ff7rt::screen::Kind::kAo;
      ao.ao_rays = rays;
      ao.ao_radius = radius;
      ao.ao_frame = frame;
      ao.ao_white = white;
      ao.ao_normal_bias *= bias_scale;
      ao.ao_normal_scale *= bias_scale;
      if (!opaque) manager.AlphaLimits(ao.alpha_limits);
      ao_pass.Record(list, ao_scene, ao, out->GetGPUVirtualAddress(),
                     detail_out != nullptr ? detail_out->GetGPUVirtualAddress() : 0, first_draw);
    });
    return gpu.ReadArray<float>(out, size_t{width} * height);
  };
  if (!game_ao_path.empty()) {
    check(game_ao_raw.size() == size_t{width} * height, "the AO pass or the game's AO");
    const size_t pixels = size_t{width} * height;
    std::vector<uint8_t> sky(pixels, 0);
    {
      ID3D12Resource* detail_buffer = gpu.Uav(pixels * 16);
      ao_trace(32, 0, false, detail_buffer, checks.empty() ? 0 : checks.back().instances);
      const std::vector<uint32_t> d = gpu.ReadArray<uint32_t>(detail_buffer, pixels * 4);
      detail_buffer->Release();
      for (size_t i = 0; i < pixels; ++i) sky[i] = (d[i * 4 + 3] & 1u) != 0;  // ao.hlsl, SurfaceDetail's kSkyFlag
    }
    std::vector<double> reference(pixels, 0.0), mean16(pixels, 0.0), first256(pixels, 0.0);
    for (uint32_t f = 0; f < 32; ++f) {  // 32 dispatches of 32 rays: 1,024 a pixel, each its own part of the sequence
      const std::vector<float> a = ao_trace(32, f);
      for (size_t i = 0; i < pixels; ++i) {
        reference[i] += a[i] / 32.0;
        if (f < 8) first256[i] += a[i] / 8.0;  // the first 256 rays, for the contact check's bias comparison
      }
    }
    std::vector<float> one;
    for (uint32_t f = 0; f < 16; ++f) {
      const std::vector<float> a = ao_trace(2, f);
      if (f == 0) one = a;
      for (size_t i = 0; i < pixels; ++i) mean16[i] += a[i] / 16.0;
    }
    std::vector<double> d1, d16, dgame;
    double sum_ref = 0, sum_game = 0;
    double by_chance = 0;  // the mean |difference| as many rays of white noise would leave (32 a pixel)
    std::vector<double> openness;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;  // the game's AO against the reference: a least-squares line
    uint32_t surface = 0;
    for (size_t i = 0; i < pixels; ++i) {
      if (sky[i]) continue;
      ++surface;
      const double game_value = game_ao_raw[i] / 255.0;
      d1.push_back(std::fabs(one[i] - reference[i]));
      d16.push_back(std::fabs(mean16[i] - reference[i]));
      dgame.push_back(game_value - reference[i]);
      sum_ref += reference[i];
      sum_game += game_value;
      openness.push_back(reference[i]);
      by_chance += std::sqrt(2 / 3.14159265 * std::max(0.0, double{reference[i]} * (1 - double{reference[i]})) / 32);
      sx += reference[i];
      sy += game_value;
      sxx += reference[i] * reference[i];
      sxy += reference[i] * game_value;
    }
    const auto mean_of = [](const std::vector<double>& v) {
      double s = 0;
      for (const double x : v) s += x;
      return v.empty() ? 0.0 : s / v.size();
    };
    const auto percentile = [](std::vector<double> v, double p) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[std::min(v.size() - 1, static_cast<size_t>(p * v.size()))];
    };
    const double m1 = mean_of(d1), m16 = mean_of(d16), p16 = percentile(d16, 0.99);
    const double fit_n = surface, slope = (fit_n * sxy - sx * sy) / std::max(1e-9, fit_n * sxx - sx * sx),
                 intercept = (sy - slope * sx) / std::max(1.0, fit_n);
    std::printf(
        "AO: the game's against the reference as a line: game = %.3f + %.3f x ours (at ours 1: %.3f); ours "
        "over 0.95 on %.1f%% of the surface, the game's on %.1f%%\n",
        intercept, slope, intercept + slope,
        100.0 * std::count_if(reference.begin(), reference.end(), [](double v) { return v > 0.95; }) / pixels,
        100.0 * std::count_if(game_ao_raw.begin(), game_ao_raw.end(), [](uint8_t v) { return v > 242; }) / pixels);
    std::printf(
        "AO (stage 3): %u surface pixels; the reference (1,024 rays a pixel, %.0f cm) mean %.3f, the game's "
        "%.3f (the game's minus the reference: mean %+.3f, median %+.3f); 2 rays a pixel: one frame's "
        "|difference| mean %.3f (99th percentile %.3f), 16 frames' mean %.3f (99th percentile %.3f; as many rays of "
        "white noise would leave a mean of %.3f)\n",
        surface, radius, surface ? sum_ref / surface : 0.0, surface ? sum_game / surface : 0.0, mean_of(dgame),
        percentile(dgame, 0.5), m1, percentile(d1, 0.99), m16, p16, by_chance / std::max(1u, surface));
    // (By the scene's own openness: a street has something within five metres of every pixel.)
    check(m16 <= 0.6 * by_chance / std::max(1u, surface) && p16 <= 0.10,
          "the AO's 16 frames against the reference: mean " + std::to_string(m16) + ", 99th percentile " +
              std::to_string(p16));

    // "Every effect as NVIDIA intends" (docs/plan.md, stage 6): the RR form's AO, white noise a pixel and frame in
    // place of the R2 sequence. Check 1: its mean over 64 frames of 2 rays against the reference within the 16 frames'
    // bounds above. Check 2 (NVIDIA's Ray Reconstruction guide, 3.5): each frame's AO less the pixel's mean over 32
    // frames, correlated between neighbours and between a pixel's successive frames at most 0.1, beside R2's.
    {
      const auto correlations = [&](bool white, double out[3]) {
        std::vector<std::vector<float>> frames;
        std::vector<double> mean(pixels, 0.0);
        for (uint32_t f = 0; f < 32; ++f) {
          frames.push_back(ao_trace(2, 300 + f, false, nullptr, 0, 1.0f, white));
          for (size_t i = 0; i < pixels; ++i) mean[i] += frames.back()[i] / 32.0;
        }
        const auto corr = [&](int dx, int dy, int df) {
          double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, n = 0;
          for (size_t f = 0; f + df < frames.size(); ++f)
            for (uint32_t y = 0; y + dy < height; ++y)
              for (uint32_t x = 0; x + dx < width; ++x) {
                const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
                if (sky[a_at] || sky[b_at]) continue;
                const double a = frames[f][a_at] - mean[a_at], b = frames[f + df][b_at] - mean[b_at];
                sa += a, sb += b, sab += a * b, saa += a * a, sbb += b * b, ++n;
              }
          const double ca = saa - sa * sa / n, cb = sbb - sb * sb / n;
          return ca > 0 && cb > 0 ? (sab - sa * sb / n) / std::sqrt(ca * cb) : 0.0;
        };
        out[0] = corr(1, 0, 0);
        out[1] = corr(0, 1, 0);
        out[2] = corr(0, 0, 1);
      };
      std::vector<double> white_mean(pixels, 0.0), dw;
      for (uint32_t f = 0; f < 64; ++f) {
        const std::vector<float> a = ao_trace(2, 500 + f, false, nullptr, 0, 1.0f, true);
        for (size_t i = 0; i < pixels; ++i) white_mean[i] += a[i] / 64.0;
      }
      for (size_t i = 0; i < pixels; ++i)
        if (!sky[i]) dw.push_back(std::fabs(white_mean[i] - reference[i]));
      double r2[3], white[3];
      correlations(false, r2);
      correlations(true, white);
      const double mw = mean_of(dw), pw = percentile(dw, 0.99);
      std::printf(
          "AO, the RR form (white noise a pixel and frame): 64 frames of 2 rays against the reference "
          "|difference| mean %.3f (99th percentile %.3f); each frame's noise correlated with the pixel to the "
          "right %.3f, below %.3f, with its next frame %.3f (R2 over frames: %.3f, %.3f, %.3f)\n",
          mw, pw, white[0], white[1], white[2], r2[0], r2[1], r2[2]);
      check(mw <= 0.02 && pw <= 0.10, "the RR form's AO against the reference");
      check(std::fabs(white[0]) <= 0.1 && std::fabs(white[1]) <= 0.1 && std::fabs(white[2]) <= 0.1,
            "the RR form's AO noise is correlated across pixels or frames");
    }

    // The plan's other offline checks of the AO (docs/plan.md, "Stage 3", Checks). The masked materials' holes: the
    // same rays with every masked triangle opaque occlude at least as much on every pixel (a hole only lets a ray go
    // further), and visibly more somewhere (Kalm's foliage, banners and baskets).
    {
      std::vector<double> holes(pixels, 0.0), opaque(pixels, 0.0);
      for (uint32_t f = 0; f < 4; ++f) {
        const std::vector<float> a = ao_trace(32, f), b = ao_trace(32, f, true);
        for (size_t i = 0; i < pixels; ++i) {
          holes[i] += a[i] / 4.0;
          opaque[i] += b[i] / 4.0;
        }
      }
      uint64_t darker = 0, lighter = 0;
      for (size_t i = 0; i < pixels; ++i) {
        darker += holes[i] < opaque[i] - 1e-5;
        lighter += holes[i] > opaque[i] + 0.05;
      }
      std::printf(
          "AO through the masked materials' holes (128 rays a pixel): lighter by over 0.05 than with every "
          "masked triangle opaque on %llu pixels, darker on %llu\n",
          static_cast<unsigned long long>(lighter), static_cast<unsigned long long>(darker));
      check(darker == 0, "a hole in a masked material made the AO darker");
      check(lighter > 0, "no masked material's hole lets the AO's rays through");
    }
    // No halos and contact, from the detail form (each pixel's surface point; whether the camera sees a character or
    // prop there; whether one is within 10 cm of the surface) and the reference:
    // - no halos: background pixels within 8 px of a silhouette too far in front of them to occlude them (nearer the
    //   camera by over 20%, and over the AO's radius away in 3D) are no darker than the same background 12-24 px from
    //   one, by at most 0.02 (a screen-space AO darkens them: the game's figure beside it). Every 4th pixel in x and y;
    // - contact (where a character or prop is within 10 cm of the surface seen, and it is not that character or prop):
    //   our rays start a bias off the surface, and must still see what touches it: the same 256 rays with a quarter of
    //   the biases darken those pixels by at most 0.01 more on average. And ours darkens them at least as much as the
    //   game's does, each against its own open ground (where nothing of ours is within the radius: ours there is 1,
    //   the game's about 0.85; written before building as "ours at most the game's", which compared the game's lower
    //   level everywhere as well as at contact).
    {
      ID3D12Resource* detail_buffer = gpu.Uav(pixels * 16);
      const uint32_t first_draw = checks.empty() ? 0 : checks.back().instances;
      ao_trace(32, 0, false, detail_buffer, first_draw);
      const std::vector<uint32_t> d = gpu.ReadArray<uint32_t>(detail_buffer, pixels * 4);
      detail_buffer->Release();
      constexpr uint32_t kSky = 1, kOnDraw = 2, kNearDraw = 4;  // ao.hlsl, SurfaceDetail
      float camera[3];
      memcpy(camera, view_bytes.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
      std::vector<float> pos(pixels * 3), from_camera(pixels, 0.0f);  // the distance from the camera (0: the sky)
      for (size_t i = 0; i < pixels; ++i) {
        memcpy(&pos[i * 3], &d[i * 4], 12);
        if ((d[i * 4 + 3] & kSky) != 0) continue;
        const float dx = pos[i * 3] - camera[0], dy = pos[i * 3 + 1] - camera[1], dz = pos[i * 3 + 2] - camera[2];
        from_camera[i] = std::sqrt(dx * dx + dy * dy + dz * dz);
      }
      const int kWindow = 24;
      double near_ours = 0, near_game = 0, ring_ours = 0, ring_game = 0;
      uint64_t near_n = 0, ring_n = 0;
      for (int y = 0; y < int(height); y += 4)
        for (int x = 0; x < int(width); x += 4) {
          const size_t i = size_t(y) * width + x;
          if (from_camera[i] == 0) continue;
          const float limit = 0.8f * from_camera[i];
          int nearest = 1 << 30;  // the squared pixel distance to the nearest such silhouette pixel
          for (int dy = -kWindow; dy <= kWindow; ++dy) {
            const int yy = y + dy;
            if (yy < 0 || yy >= int(height)) continue;
            for (int dx = -kWindow; dx <= kWindow; ++dx) {
              const int xx = x + dx;
              if (xx < 0 || xx >= int(width) || dx * dx + dy * dy >= nearest) continue;
              const size_t j = size_t(yy) * width + xx;
              if (from_camera[j] == 0 || from_camera[j] >= limit) continue;
              const float ex = pos[j * 3] - pos[i * 3], ey = pos[j * 3 + 1] - pos[i * 3 + 1],
                          ez = pos[j * 3 + 2] - pos[i * 3 + 2];
              if (ex * ex + ey * ey + ez * ez <= radius * radius) continue;
              nearest = dx * dx + dy * dy;
            }
          }
          const double game_value = game_ao_raw[i] / 255.0;
          if (nearest <= 64) {
            near_ours += reference[i];
            near_game += game_value;
            ++near_n;
          } else if (nearest >= 144 && nearest <= kWindow * kWindow) {
            ring_ours += reference[i];
            ring_game += game_value;
            ++ring_n;
          }
        }
      const double halo_ours = near_n && ring_n ? ring_ours / ring_n - near_ours / near_n : 0.0,
                   halo_game = near_n && ring_n ? ring_game / ring_n - near_game / near_n : 0.0;
      std::printf(
          "AO halos: background within 8 px of a silhouette too far in front to occlude it, %llu pixels, "
          "against the same background 12-24 px from one, %llu pixels: ours darker there by %+.3f (%.3f "
          "against %.3f), the game's by %+.3f (%.3f against %.3f)\n",
          static_cast<unsigned long long>(near_n), static_cast<unsigned long long>(ring_n), halo_ours,
          near_n ? near_ours / near_n : 0.0, ring_n ? ring_ours / ring_n : 0.0, halo_game,
          near_n ? near_game / near_n : 0.0, ring_n ? ring_game / ring_n : 0.0);
      check(near_n >= 100 && ring_n >= 100, "too few background pixels near silhouettes to judge halos");
      check(halo_ours <= 0.02, "our AO darkens the background near silhouettes: " + std::to_string(halo_ours));
      if (bias_sweep) {
        // Match the ray directions at each offset. Report the two populations separately.
        // A change over whole surfaces signals self-occlusion even if the contacts improve.
        for (float bias : {2.0f, 1.0f, 0.75f, 0.5f, 0.25f, 0.125f, 0.1f, 0.0625f, 0.03125f, 0.015625f}) {
          double values[3] = {}, counts[3] = {}, opened = 0.0, affected = 0.0;
          std::vector<double> mean(pixels);
          for (uint32_t f = 0; f < 8; ++f) {
            const auto a = ao_trace(32, f, false, nullptr, 0, bias / ff7rt::screen::kDefaultAoBias);
            for (size_t i = 0; i < pixels; ++i) mean[i] += a[i] / 8.0;
          }
          for (size_t i = 0; i < pixels; ++i) {
            const uint32_t flags = d[i * 4 + 3];
            if (flags & kSky) continue;
            const size_t category = flags & kOnDraw ? 2 : flags & kNearDraw ? 1 : 0;
            values[category] += mean[i];
            ++counts[category];
            if (first256[i] >= 0.99 && category == 0) {
              ++opened;
              affected += mean[i] < 0.90;
            }
          }
          std::printf("bias %.4f cm: scenery %.6f, contact %.6f, on draws %.6f, change on open ground %.5f%%\n", bias,
                      values[0] / std::max(1., counts[0]), values[1] / std::max(1., counts[1]),
                      values[2] / std::max(1., counts[2]), 100. * affected / std::max(1., opened));
        }
      }
      std::vector<double> quarter(pixels, 0.0);  // the first 256 rays again, a quarter of the biases
      for (uint32_t f = 0; f < 8; ++f) {
        const std::vector<float> a = ao_trace(32, f, false, nullptr, 0, 0.25f);
        for (size_t i = 0; i < pixels; ++i) quarter[i] += a[i] / 8.0;
      }
      double contact_ours = 0, contact_game = 0, contact_256 = 0, contact_quarter = 0, open_ours = 0, open_game = 0;
      uint64_t contact_n = 0, on_draws = 0, open_n = 0;
      const double open_from = std::min(0.99, percentile(openness, 0.9));  // open ground: the most open tenth, or more
      for (size_t i = 0; i < pixels; ++i) {
        const uint32_t flags = d[i * 4 + 3];
        on_draws += (flags & kOnDraw) != 0;
        if ((flags & kSky) != 0) continue;
        const double game_value = game_ao_raw[i] / 255.0;
        if (reference[i] >= open_from) {
          open_ours += reference[i];
          open_game += game_value;
          ++open_n;
        }
        if ((flags & kOnDraw) != 0 || (flags & kNearDraw) == 0) continue;
        contact_ours += reference[i];
        contact_game += game_value;
        contact_256 += first256[i];
        contact_quarter += quarter[i];
        ++contact_n;
      }
      const double n = std::max<double>(double(contact_n), 1.0), o = std::max<double>(double(open_n), 1.0);
      const double lost = (contact_256 - contact_quarter) / n;
      const double darkening_ours = open_ours / o - contact_ours / n, darkening_game = open_game / o - contact_game / n;
      std::printf(
          "AO contact: %llu pixels with a character or prop within 10 cm (not on one; %llu pixels show one): "
          "ours %.3f on average, the game's %.3f; with a quarter of the biases ours %.3f darker; on open "
          "ground (%llu pixels) ours %.3f, the game's %.3f: contact darker than it by %.3f in ours, %.3f in "
          "the game's\n",
          static_cast<unsigned long long>(contact_n), static_cast<unsigned long long>(on_draws), contact_ours / n,
          contact_game / n, lost, static_cast<unsigned long long>(open_n), open_ours / o, open_game / o, darkening_ours,
          darkening_game);
      check(contact_n >= 100 && open_n >= 100, "too few contact or open ground pixels");
      check(lost <= 0.01,
            "our AO's biases lose the occlusion where characters and props touch the surface: " + std::to_string(lost));
      check(darkening_ours >= darkening_game,
            "our AO darkens contact with characters and props less than the game's (each against its open ground)");
    }
    if (!ao_images.empty()) {  // the AO as 8-bit grayscale raw (width x height), for tools/ao_images.py
      const auto save = [&](const char* suffix, const auto& v) {
        std::vector<uint8_t> bytes(pixels);
        for (size_t i = 0; i < pixels; ++i)
          bytes[i] = static_cast<uint8_t>(std::clamp(double(v[i]), 0.0, 1.0) * 255 + 0.5);
        std::ofstream(ao_images + suffix, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), pixels);
      };
      save("_reference.raw", reference);
      save("_one.raw", one);
      save("_mean16.raw", mean16);
    }
  }

  // The AO pass in game form at its stand-in draw (tests/pixel_pass.hpp): its texture, the game's AO and what ours
  // should leave, and the game's scissor at its draw.
  ff7rt::screen::Inputs ao_in;
  std::vector<uint8_t> ao_start, ao_expected;
  std::vector<double> ao_exact;  // what ours should be before its rounding to 8 bits, in 8-bit units
  // The largest distance of a texture our AO pass left from the exact values: Direct3D lets the GPU's float to UNORM
  // conversion be off by up to 0.6 of a step (this PC's rounds a value within about 0.05 of a half down).
  const auto ao_worst = [&](const std::vector<uint8_t>& after) {
    double worst = after.size() == ao_exact.size() ? 0.0 : 255.0;
    for (size_t i = 0; i < ao_exact.size() && i < after.size(); ++i)
      worst = std::max(worst, std::fabs(after[i] - ao_exact[i]));
    return worst;
  };
  constexpr double kUnormTolerance = 0.6 + 0.01;  // and the pow's float error
  const PassTexture ao_texture = {DXGI_FORMAT_R8_UNORM, 1, &ao_start, &ao_expected};
  const D3D12_RECT ao_scissor = {16, 16, static_cast<LONG>(width) - 16, static_cast<LONG>(height) - 16};
  {
    ff7rt::screen::Inputs in;
    in.view = view->GetGPUVirtualAddress();
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    manager.AlphaLimits(in.alpha_limits);

    // The AO in game form (src/direct/screen_pass.cpp, ao.hlsl's AoPS) against the compute form, traced again here:
    // frame 0's 2 rays a pixel, mapped by a strength and a power other than 1 (the map's own code runs), into an R8
    // texture holding the game's AO, inside the stand-in for the game's light draw with its scissor 16 pixels inside
    // the texture: our pass covers the resolve's viewport (the whole texture) and the game's scissor is back for its
    // draw. Every texel within the GPU's rounding to 8 bits of the compute form's (the same rays: a ray that hit or
    // missed in only one form moves a texel by more).
    if (ao_on) {
      const std::vector<float> ao_one = ao_trace(2, 0);
      ao_in = in;
      ao_in.kind = ff7rt::screen::Kind::kAo;
      ao_in.light = 0;
      ao_in.ao_rays = 2;
      ao_in.ao_frame = 0;
      ao_in.ao_radius = radius;
      ao_in.ao_strength = 0.8f;
      ao_in.ao_power = 1.5f;
      ao_in.own_rect = true;
      ao_in.viewport = {0, 0, float(width), float(height), 0, 1};
      ao_start = game_ao_raw;
      ao_expected.resize(ao_one.size());
      ao_exact.resize(ao_one.size());
      for (size_t i = 0; i < ao_one.size(); ++i) {
        ao_exact[i] = std::pow(std::clamp(1.0 - 0.8 * (1.0 - ao_one[i]), 0.0, 1.0), 1.5) * 255.0;
        ao_expected[i] = static_cast<uint8_t>(std::lround(ao_exact[i]));
      }
      std::string ao_why;
      const PixelPassResult a = CheckPixelPass(gpu, game.arena, stand_in, ao_in, depth, gbuffer, gbuffer_b, nullptr,
                                               ao_texture, width, height, &ao_why, nullptr, nullptr, &ao_scissor);
      // Where the texels off by 1 are: near a rounding edge (the exact value's fraction within 0.05 of one half) or
      // not, above or below ours.
      uint64_t near_edge = 0, above = 0, unoccluded = 0;
      for (size_t i = 0; i < ao_one.size() && i < a.after.size(); ++i) {
        if (a.after[i] == ao_expected[i]) continue;
        near_edge += std::fabs(ao_exact[i] - std::floor(ao_exact[i]) - 0.5) < 0.05;
        above += a.after[i] > ao_expected[i];
        unoccluded += ao_one[i] >= 1.0f;
      }
      const double worst = ao_worst(a.after);
      std::printf(
          "AO in game form: %s; texels unlike the compute form's rounded %llu (by more than 1: %llu) of %zu, "
          "of them within 0.05 of a rounding edge %llu, above it %llu, unoccluded %llu; furthest from the "
          "exact value %.3f of a step; the game's draw after it differs from its draw over the texture it "
          "left on %llu pixels\n",
          a.ran ? "ran" : ao_why.c_str(), static_cast<unsigned long long>(a.differ),
          static_cast<unsigned long long>(a.over_one), ao_one.size(), static_cast<unsigned long long>(near_edge),
          static_cast<unsigned long long>(above), static_cast<unsigned long long>(unoccluded), worst,
          static_cast<unsigned long long>(a.draw_differs));
      check(a.ran, "the AO in game form did not run: " + ao_why);
      check(worst <= kUnormTolerance,
            "the AO in game form is further from the compute form's than the GPU's "
            "rounding to 8 bits allows: " +
                std::to_string(worst));
      check(a.draw_differs == 0, "the game's draw after our AO pass is not the one over the texture it left");

      // Build 2's check 2 (docs/plan.md, "Build 2 of the probes"): where our scene does not fit the view (its
      // verdict's first word not 0: the pause menu), the AO pass leaves the game's AO as it was.
      ff7rt::screen::Inputs unfit = ao_in;
      ID3D12Resource* verdict = gpu.Uav(ff7rt::scene_fit::BufferBytes(width, height), 1);
      unfit.fit = verdict->GetGPUVirtualAddress();
      const PassTexture unchanged = {DXGI_FORMAT_R8_UNORM, 1, &ao_start, &ao_start};
      std::string unfit_why;
      const PixelPassResult u = CheckPixelPass(gpu, game.arena, stand_in, unfit, depth, gbuffer, gbuffer_b, nullptr,
                                               unchanged, width, height, &unfit_why, nullptr, nullptr, &ao_scissor);
      verdict->Release();
      std::printf("AO in game form where our scene does not fit the view: %s; texels unlike the game's %llu\n",
                  u.ran ? "ran" : unfit_why.c_str(), static_cast<unsigned long long>(u.differ));
      check(u.ran && u.differ == 0, "where our scene does not fit the view the AO pass changed the game's AO");
    }

    // The AO in a frame of its own, as in game: the frame's scene at the AO texture's first reader (AtLightDraw with
    // the AO's timing), our AO with it; its GPU time read back.
    if (!ao_expected.empty()) {
      ff7rt::capture::ListWork ao_work;
      ff7rt::capture::Manager::SceneView framed_scene;
      PixelPassResult ao_framed;
      std::string ao_framed_why;
      const uint64_t ao_ns = manager.stats().gpu_ns[ff7rt::capture::Manager::kAoPass];
      frames.lighting = [&]() {
        const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, frames.frame_index);
        ao_framed = CheckPixelPass(
            gpu, game.arena, stand_in, ao_in, depth, gbuffer, gbuffer_b, nullptr, ao_texture, width, height,
            &ao_framed_why,
            [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs* pass_in) {
              if (!manager.AtLightDraw(list, &ao_work, ao_in.view, key, &framed_scene, &ao_framed_why,
                                       ff7rt::capture::Manager::kAoPass))
                return false;
              pass_in->TakeScene(framed_scene);
              return true;
            },
            [&](ID3D12GraphicsCommandList* list, ff7rt::screen::Inputs*) {
              manager.AtPassDone(list, &ao_work);
              manager.AtClose(list, &ao_work);
              manager.AtExecute(gpu.queue(), &ao_work);
              return true;
            },
            &ao_scissor);
      };
      frames.Run();
      frames.lighting = nullptr;
      for (int i = 0; i < 4; ++i) frames.Run();  // the timing read back
      const double ao_ms = (manager.stats().gpu_ns[ff7rt::capture::Manager::kAoPass] - ao_ns) / 1e6;
      const double framed_worst = ao_worst(ao_framed.after);
      std::printf(
          "AO in a frame of its own: %s; texels unlike the compute form's rounded %llu (by more than 1: %llu), "
          "furthest from the exact value %.3f of a step; the game's draw after it differs on %llu pixels; GPU: "
          "the AO pass %.3f ms (%ux%u, 2 rays a pixel)\n",
          ao_framed.ran ? "ran" : ao_framed_why.c_str(), static_cast<unsigned long long>(ao_framed.differ),
          static_cast<unsigned long long>(ao_framed.over_one), framed_worst,
          static_cast<unsigned long long>(ao_framed.draw_differs), ao_ms, width, height);
      check(ao_framed.ran, "the AO in a frame of its own did not run: " + ao_framed_why);
      check(framed_worst <= kUnormTolerance, "the frame's TLAS gives another AO than the check's");
      check(ao_framed.draw_differs == 0, "the game's state after the framed AO pass");
      check(ao_ms > 0, "the AO pass's timing was not read back");
      kalm.CheckBatches();
    }
  }

  out->Release();
  heap->Release();
  gbuffer->Release();
  gbuffer_b->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
