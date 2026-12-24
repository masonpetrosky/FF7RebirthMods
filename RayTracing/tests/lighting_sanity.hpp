// Fixture-free sun, local shadow and AO checks for fit_seen_test's wall. We run the
// compute versions of the same HLSL with the constants packed by the in-game code.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"
#include "kAoTrace.h"
#include "kBakeGuidance.h"
#include "kLocalVisibility.h"
#include "kSunVisibility.h"
#include "screen_pass.hpp"
#include "textures.hpp"

namespace ff7rt::test {

struct LightingScenes {
  D3D12_GPU_VIRTUAL_ADDRESS clear, blocked, middle, distant, edge_left, edge_right;
};

inline void CheckBakeGuidance(Gpu& gpu, Checks& check) {
  using Microsoft::WRL::ComPtr;
  constexpr size_t kPixels = 8192, kStride = 13 * 4, kValues = kPixels * kStride;
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 0, 1, 0, "bake guidance", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kBakeGuidance, sizeof(kBakeGuidance), "bake guidance", &error));
  ComPtr<ID3D12Resource> out;
  out.Attach(gpu.Uav(kValues * 4));
  if (!root || !pso || !out) {
    check(false, "bake guidance resources: " + error);
    return;
  }
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootUnorderedAccessView(0, out->GetGPUVirtualAddress());
    list->Dispatch(kPixels / 64, 1, 1);
  });
  const auto values = gpu.ReadArray<float>(out.Get(), kValues);
  if (values.size() != kValues) {
    check(false, "bake guidance readback");
    return;
  }
  bool bounded = true, stable = true, bypass = true, reflects = true, sequence = true;
  for (size_t i = 0; i < kPixels; ++i) {
    const float* v = &values[i * kStride];
    sequence &= v[48] == 1;
    const bool path = (i & 1) != 0;
    const float exposure = std::exp2(static_cast<int>((i >> 1) & 15) - 8.0f);
    const float ratio = static_cast<float>(i >> 5) / 8;
    bounded &= v[3] == 3;
    for (int c = 0; c < 3; ++c) {
      const float base = exposure * (0.5f * (1 << c));
      const float gain = v[c] / base;
      const float skin = v[44 + c] / base;
      bounded &= v[47] == 3 && std::abs(skin - (1 + 0.4f * (gain - 1))) < 1e-5f;
      bounded &= skin >= (path ? 0.899f : 0.926f) && skin <= (path ? 1.301f : 1.221f);
      bounded &= gain >= (path ? 0.749f : 0.816f) && gain <= (path ? 1.75f : 1.55f);
      if (i >= 32) bounded &= v[c] > values[(i - 32) * kStride + c];
      if (ratio == 1) bounded &= v[c] == base;
      const float unit = values[((i & ~size_t{30}) | 16) * kStride + c];
      stable &= std::abs(v[c] / exposure - unit) < 1e-5f && v[c] == v[4 + c] && v[8 + c] == 0;
      bypass &= v[12 + c] == base && v[16 + c] == base * ratio;
      bypass &= v[28 + c] == base && v[32 + c] == ((i & 1) ? v[c] : base);
      bounded &= std::isfinite(v[24 + c]) && v[24 + c] > 0;
      const float blue_light = 0.2126f * v[24] + 0.7152f * v[25] + 0.0722f * v[26];
      const float scale = blue_light / (0.9659f * exposure);
      bounded &= scale >= (path ? 0.749f : 0.816f) && scale <= (path ? 1.751f : 1.551f);
    }
    bypass &= v[15] == 0 && v[19] == 2;
    // Constant radiance from hits and capture stays constant at every roughness and sky fraction.
    reflects &= v[23] >= 2 && v[23] <= 3;
    for (int c = 0; c < 3; ++c) reflects &= std::abs(v[20 + c] / (1 << c) + v[23] - 3) < 1e-5f;
    if (i >= 32) reflects &= v[20] <= values[(i - 32) * kStride + 20] + 1e-5f;
    for (int c = 0; c < 3; ++c) reflects &= std::abs(v[36 + c] / (1 << c) + v[39] - 3) < 1e-5f;
    const size_t roughness = i / 32;
    if (!path || roughness <= 19) reflects &= std::abs(v[36] - v[20]) < 1e-5f;
    if (path && roughness >= 63) reflects &= std::abs(v[36] - .20f * v[20]) < 1e-5f;
    if (i >= 32) {
      const float previous = values[(i - 32) * kStride + 36];
      reflects &= v[36] <= previous + 1e-5f && previous - v[36] < 0.032f;
    }
    // A polished mirror, the ship's woven pattern, an unpolished floor and brass trim.
    if (roughness <= 19 && (i & 30) == 0) reflects &= v[36] == 1;
    if (i == 79 * 32) reflects &= v[36] >= .20f && v[36] < .26f;
    if (i == 172 * 32) reflects &= v[36] == 0;
    if (i == 96 * 32 + 1) reflects &= v[36] >= .15f && v[36] < .19f;
    const float sky = float((i >> 1) & 15) / 15;
    const float weight = values[(i & ~size_t{30}) * kStride + 36];
    reflects &= std::abs(v[43] - (3 + (2 * sky - 1) * weight)) < 1e-5f;
    if (i == 0) reflects &= v[20] == 1;
    if (i == 255 * 32) reflects &= v[20] == 0;
    if (i == 255 * 32 + 1) reflects &= v[20] > 0.5f;
  }
  check(sequence, "character Sobol directions differ from the reference sequence");
  check(bounded, "bake-guided response must be bounded, monotonic and neutral at equal light");
  check(stable, "bake-guided response changed with exposure, brightened black or fed itself back");
  check(bypass, "sky and raw reference samples must bypass guidance");
  check(reflects, "reflection lost energy, inverted roughness or lost metal glints");
  std::printf("Bake guidance: %zu samples across 16 exposure levels and two modes\n", kPixels);
}

inline void CheckLighting(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                          ID3D12Resource* view, const LightingScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  using screen::Kind;
  CheckBakeGuidance(gpu, check);
  const size_t pixels = size_t{width} * height;
  // GBufferA: the wall's normal points towards the camera (-X). GBufferB: default lit.
  std::vector<uint8_t> bytes(4 * pixels);
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 1] = bytes[4 * i + 2] = 128;
  ComPtr<ID3D12Resource> normal, material, dummy, light;
  normal.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 3] = 1;
  material.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  // The meshes are opaque. Bind valid storage for the unused cut-out geometry tables.
  dummy.Attach(gpu.Upload(std::vector<uint32_t>(64)));
  std::vector<float> rows(28);
  rows[7] = 1.0f / 2000;  // a point light at the camera, 20 m radius
  rows[12] = -1;          // a sun in the -X direction
  rows[20] = -2;          // no spot cone
  light.Attach(gpu.Upload(rows));
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  if (!normal || !material || !light || !dummy || FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "lighting test resources");
    return;
  }
  auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  for (auto* texture : {depth, normal.Get(), material.Get()}) {
    gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
    cpu.ptr += gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  }
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  D3D12_DESCRIPTOR_RANGE1 range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootTable(&range)};
  for (UINT i = 3; i <= 6; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(compute::RootConstants(0, 99, screen::kConstants));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "lighting sanity", &error));
  if (!root) {
    check(false, error);
    return;
  }
  const auto test = [&](Kind kind, const auto& shader, const char* name) {
    ComPtr<ID3D12PipelineState> pso;
    pso.Attach(compute::MakePipeline(gpu.device, root.Get(), shader, sizeof(shader), name, &error));
    if (!pso) {
      check(false, error);
      return;
    }
    for (bool soft : {false, true}) {
      screen::Inputs in;
      in.kind = kind;
      in.ao_white = in.sun_disc = in.local_soft = soft;
      in.ao_rays = soft ? 1 : 2;
      in.ao_radius = 500;  // Original long-range stress case, independent of the player's radius.
      std::vector<float> previous;
      uint32_t frame = 0;
      const auto run = [&](D3D12_GPU_VIRTUAL_ADDRESS tlas, const char* place, double expected, double tolerance,
                           std::vector<uint32_t>* capture = nullptr) {
        in.ao_frame = in.local_frame = in.sun_frame = frame++;
        uint32_t constants[screen::kConstants];
        screen::PackConstants(in, constants);
        constants[4] = width;
        ComPtr<ID3D12Resource> out;
        out.Attach(gpu.Uav(pixels * 4));
        if (!out) {
          check(false, "lighting test output");
          return;
        }
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ID3D12DescriptorHeap* heaps[] = {heap.Get()};
          list->SetDescriptorHeaps(1, heaps);
          list->SetComputeRootSignature(root.Get());
          list->SetPipelineState(pso.Get());
          list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
          list->SetComputeRootShaderResourceView(1, tlas);
          for (UINT i = 2; i <= 4; ++i) list->SetComputeRootShaderResourceView(i, dummy->GetGPUVirtualAddress());
          list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
          list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
          list->SetComputeRoot32BitConstants(7, screen::kConstants, constants, 0);
          list->SetComputeRootConstantBufferView(8, light->GetGPUVirtualAddress());
          list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        });
        const std::string label = std::string(name) + (soft ? " RR " : " hard ") + place;
        double sum = 0;
        bool valid = true;
        if (kind == Kind::kAo) {
          auto samples = gpu.ReadArray<float>(out.Get(), pixels);
          size_t changed = 0;
          for (size_t i = 0; i < samples.size(); ++i) {
            const float a = samples[i];
            valid &= std::isfinite(a) && a >= 0 && a <= 1;
            sum += a;
            if (!previous.empty() && std::fabs(a - previous[i]) > 0.001f) ++changed;
          }
          if (soft && tlas == scenes.blocked && in.ao_radius == 150) {
            if (!previous.empty()) check(changed > pixels * 0.8, label + " random sequence did not advance");
            previous = std::move(samples);
          }
        } else {
          size_t partial = 0;
          auto image = gpu.ReadArray<uint32_t>(out.Get(), pixels);
          for (auto v : image) {
            valid &= v == 0 || v == 255 || (in.shadow_pair && v == 128);
            if (v == 128) ++partial;
            sum += v / 255.0;
          }
          if (capture) *capture = std::move(image);
          if (in.shadow_pair && tlas == scenes.edge_left) check(partial > 0, label + " no half-lit penumbra");
        }
        const double mean = sum / pixels;
        check(valid && std::abs(mean - expected) <= tolerance, label + " mean " + std::to_string(mean));
      };
      run(scenes.clear, "open", 1, 0);
      run(scenes.blocked, "blocked", 0, kind == Kind::kAo ? 0.08 : 0);
      run(scenes.clear, "open again", 1, 0);
      if (kind != Kind::kAo) {
        // The 1000 cm wall is lit to the left of the sheet. Perspective moves the point
        // light's edge a little farther from centre. The return trip catches stale visibility.
        run(scenes.edge_left, "edge left", 0.375, 0.02);
        run(scenes.edge_right, "edge right", 0.625, 0.02);
        run(scenes.edge_left, "edge left again", 0.375, 0.02);
        run(scenes.distant, "distant caster", 0, 0);
        if (soft) {
          auto area = rows;
          area[24] = kind == Kind::kSun ? 0.25f : 120.0f;
          light.Attach(gpu.Upload(area));
          in.shadow_pair = true;
          run(scenes.clear, "quality open", 1, 0);
          run(scenes.edge_left, "quality edge", 0.375, 0.025);
          run(scenes.blocked, "quality closed", 0, 0);
          // Alternate the occluder between two positions. Accumulate each
          // pose separately, so a moving shadow does not count as noise.
          constexpr uint32_t samples = 24;
          const auto variance = [&](bool pair) {
            in.shadow_pair = pair;
            std::vector<double> sum(pixels * 2), squared(pixels * 2);
            const uint32_t start_frame = frame;
            for (uint32_t f = 0; f < samples; ++f)
              for (size_t side = 0; side < 2; ++side) {
                std::vector<uint32_t> image;
                run(side ? scenes.edge_right : scenes.edge_left, "moving edge", side ? 0.625 : 0.375, 0.025, &image);
                if (image.size() != pixels) return -1.0;
                for (size_t p = 0; p < pixels; ++p) {
                  const double v = image[p] == 128 ? 0.5 : image[p] / 255.0;
                  sum[side * pixels + p] += v;
                  squared[side * pixels + p] += v * v;
                }
              }
            frame = start_frame;  // same first disc draw for both presets
            double scatter = 0;
            for (size_t i = 0; i < sum.size(); ++i) scatter += squared[i] - sum[i] * sum[i] / samples;
            return scatter / (2 * pixels * (samples - 1));
          };
          const double single = variance(false), paired = variance(true);
          std::printf("%s moving shadow edge variance: %.6f one ray, %.6f pair (%.3f of one)\n", name, single, paired,
                      single > 0 ? paired / single : 0.0);
          check(single > 0 && paired >= 0 && paired < 0.48 * single,
                std::string(name) + " paired visibility does not beat two independent rays");
          light.Attach(gpu.Upload(rows));
        }
      } else {
        // For a parallel plane, cos^2(theta) is uniform. The expected raw AO
        // is the integral of min(1, q/u), where q = (gap/radius)^2. Use the
        // ray's offset at the centre of the 1000 cm wall. Retain the 150 cm
        // regression check alongside the current setting and the RR sample pair.
        const auto mean_ao = [&](double gap) {
          const double lift = in.ao_normal_bias + in.ao_normal_scale * 1000.0;
          const double ratio = std::clamp((gap - lift) / in.ao_radius, 0.0, 1.0);
          const double q = ratio * ratio;
          return q > 0 ? q * (1.0 - std::log(q)) : 0.0;
        };
        for (float radius : {150.0f, screen::kDefaultAoRadius}) {
          in.ao_radius = radius;
          run(scenes.blocked, "30 cm", mean_ao(30), 0.02);
          run(scenes.blocked, "30 cm next frame", mean_ao(30), 0.02);
          run(scenes.middle, "90 cm", mean_ao(90), 0.02);
          run(scenes.distant, "180 cm", 1, 0);
        }
        if (soft) {
          in.ao_rays = 2;
          run(scenes.blocked, "quality 30 cm", mean_ao(30), 0.02);
          run(scenes.middle, "quality 90 cm", mean_ao(90), 0.02);
        }
      }
    }
  };
  test(Kind::kSun, kSunVisibility, "sun shadow");
  test(Kind::kLocal, kLocalVisibility, "local shadow");
  test(Kind::kAo, kAoTrace, "ambient occlusion");
}

}  // namespace ff7rt::test
