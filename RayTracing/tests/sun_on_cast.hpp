// The sun on the characters and props that rays meet, where the artists take part of it off their cast for a shot, and
// their own ambient light on those and on scenery where they dim that (src/probes_common.hlsli, SunOnMoving and
// AmbientLeftAt). A picture of a character in the left half, its upper part marked for the one and its lower for the
// other, before a wall marked for the ambient light: the points on them, behind them and out of the view. What it does
// to the light that comes back off them is tests/player_lighting.hpp's.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"
#include "kSunOnCast.h"
#include "sky_buffer.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace ff7rt::test {

// `view`: the View of a camera at the origin that looks along +x, its picture `tan_x` and `tan_y` wide and high at 1
// cm, reversed depth from `near_plane` cm on.
inline void CheckSunOnCast(Gpu& gpu, Checks& check, std::vector<float> view, float near_plane, float tan_x,
                           float tan_y) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kWidth = 64, kHeight = 32, kLeft = 100, kTop = 40;  // (the view rect starts away from 0, 0)
  constexpr uint32_t kTextureWidth = kWidth + kLeft, kTextureHeight = kHeight + kTop;
  constexpr float kBody = 300, kWallBehind = 500;
  float* clip = view.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP / 4;
  clip[0 * 4 + 3] = 1;           // w: the way ahead
  clip[1 * 4 + 0] = 1 / tan_x;   // clip x: to the side
  clip[2 * 4 + 1] = 1 / tan_y;   // clip y: up
  clip[3 * 4 + 2] = near_plane;  // z
  float* size = view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE / 4;
  size[0] = kWidth, size[1] = kHeight, size[2] = 1.0f / kWidth, size[3] = 1.0f / kHeight;
  view[FF7RT_VIEW_RECT_MIN / 4] = kLeft;
  view[FF7RT_VIEW_RECT_MIN / 4 + 1] = kTop;
  // (Around the view rect: a marked thing right before the camera, which nothing may read.)
  std::vector<uint8_t> depth(size_t{4} * kTextureWidth * kTextureHeight), material(depth.size());
  for (uint32_t y = 0; y < kTextureHeight; ++y)
    for (uint32_t x = 0; x < kTextureWidth; ++x) {
      const bool within = x >= kLeft && y >= kTop, body = within && x < kLeft + kWidth / 2;
      const float z = !within ? 0.999f : near_plane / (body ? kBody : kWallBehind);
      const size_t at = 4 * (size_t{y} * kTextureWidth + x);
      std::memcpy(&depth[at], &z, 4);
      const bool upper = y < kTop + kHeight / 2;
      material[at + 3] = static_cast<uint8_t>(5 | (!within ? 48 : body && upper ? 32 : 16));
    }
  struct Hit {
    const char* name;
    float along, side, up;  // cm ahead, and in the picture's halves
    int seen;  // the marks the picture shows at the point (1 the ambient light's, 2 the sun's), or -1: hidden
  };
  const Hit hits[] = {{"a body marked for the sun, in view", kBody, -0.5f, 0.5f, 2},
                      {"one marked for the ambient light", kBody, -0.5f, -0.5f, 1},
                      {"the first one's edge", kBody, -0.02f, 0.05f, 2},
                      {"the picture's corner", kBody, -0.99f, 0.98f, 2},
                      {"the wall", kWallBehind, 0.5f, 0.5f, 1},
                      {"behind a body", kBody + 8, -0.5f, 0.5f, -1},
                      {"before one", kBody - 8, -0.5f, 0.5f, -1},
                      {"behind the other", kBody + 60, -0.5f, -0.5f, -1},
                      {"before the wall", kBody, 0.5f, 0.5f, -1},
                      {"beside the picture", kBody, -1.1f, 0.5f, -1},
                      {"above it", kBody, -0.5f, 1.2f, -1},
                      {"behind the camera", -kBody, 0.5f, -0.5f, -1}};
  constexpr int kMarks = 4;  // of the pixel the ray began at: none, one of them, both
  std::vector<float> points;
  for (const Hit& h : hits)
    for (int pixel = 0; pixel < kMarks; ++pixel) {
      const float away = std::abs(h.along);
      points.insert(points.end(), {h.along, h.side * tan_x * away, h.up * tan_y * away, static_cast<float>(pixel)});
    }
  std::string error;
  D3D12_DESCRIPTOR_RANGE1 ranges[2] = {};
  for (UINT i = 0; i < 2; ++i) {
    ranges[i].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[i].NumDescriptors = 1;
    ranges[i].BaseShaderRegister = 2 * i;  // the depth at t0, G-buffer B at t2
  }
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(
      gpu.device,
      {compute::RootTable(&ranges[0]), compute::RootTable(&ranges[1]),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 11), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 20), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 20)},
      "the sun on the cast", &error));
  ComPtr<ID3D12PipelineState> pso;
  pso.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kSunOnCast, sizeof(kSunOnCast), "the sun on the cast", &error));
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  ComPtr<ID3D12DescriptorHeap> heap;
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const size_t n = points.size() / 4;
  ComPtr<ID3D12Resource> depths, materials, seen_from, asked, out;
  depths.Attach(PixelTexture(gpu, depth, kTextureWidth, kTextureHeight, DXGI_FORMAT_R32_FLOAT));
  materials.Attach(PixelTexture(gpu, material, kTextureWidth, kTextureHeight, DXGI_FORMAT_R8G8B8A8_UNORM));
  seen_from.Attach(gpu.Upload(view));
  asked.Attach(gpu.Upload(points));
  out.Attach(gpu.Uav(n * 12));
  if (!root || !pso || !heap || !depths || !materials || !seen_from || !asked || !out) {
    check(false, "the sun on the cast: " + error);
    return;
  }
  const auto step = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  for (auto* texture : {depths.Get(), materials.Get()}) {
    gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
    cpu.ptr += step;
  }
  size_t wrong = 0;
  for (const auto& [taken, ambient] :
       {std::pair{0.0f, 1.0f}, std::pair{0.4f, 0.05f}, std::pair{1.0f, 0.0f}, std::pair{-0.5f, 2.0f}}) {
    std::vector<float> level(32, 0.0f);
    level[10] = taken, level[13] = ambient;  // (sky_level.hlsli, kSunTakenAt and kFillDimAt)
    ComPtr<ID3D12Resource> sky;
    sky.Attach(UploadSky(gpu, level));
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      list->SetComputeRootSignature(root.Get());
      list->SetPipelineState(pso.Get());
      auto table = heap->GetGPUDescriptorHandleForHeapStart();
      list->SetComputeRootDescriptorTable(0, table);
      table.ptr += step;
      list->SetComputeRootDescriptorTable(1, table);
      list->SetComputeRootShaderResourceView(2, sky->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(3, seen_from->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, asked->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
      list->Dispatch(static_cast<UINT>(n), 1, 1);
    });
    const auto answers = gpu.ReadArray<float>(out.Get(), n * 3);
    if (answers.size() != n * 3) {
      check(false, "the sun on the cast: readback");
      return;
    }
    for (size_t i = 0; i < n; ++i) {
      const Hit& h = hits[i / kMarks];
      const int pixel = static_cast<int>(i % kMarks), marks = h.seen >= 0 ? h.seen : pixel;
      const float right[3] = {(marks & 2) != 0 ? 1 - taken : 1, (marks & 1) != 0 ? ambient : 1,
                              h.seen >= 0 && (h.seen & 1) != 0 ? ambient : 1};
      const char* const light[3] = {"sun", "ambient light, a character", "ambient light, scenery"};
      for (int k = 0; k < 3; ++k) {
        if (std::abs(answers[3 * i + k] - right[k]) <= 1e-5f) continue;
        ++wrong;
        std::printf("The %s: %s, a ray from a pixel with marks %d: %.3f, not %.3f\n", light[k], h.name, pixel,
                    answers[3 * i + k], right[k]);
      }
    }
  }
  std::printf("The artists' marks on what rays meet: %zu of %zu answers wrong\n", wrong, 4 * 3 * n);
  check(wrong == 0, "a ray's hit is dimmed otherwise than the picture shows it");
}

}  // namespace ff7rt::test
