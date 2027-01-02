// Execute the patched pixel shader on synthetic colours and known ray hits.
// No game assets or game process. water_detail_test DXC_DIR [--gbv]
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "common/dxc.hpp"
#include "gpu.hpp"
#include "gpu/frame_clock.hpp"
#include "kSunVS.h"
#include "kWaterDetailCS.h"
#include "kWaterDetailPS.h"
#include "kWaterUpdateCS.h"
#include "textures.hpp"
#include "water/water_clock.hpp"
#include "water/water_patch.hpp"

namespace {

using namespace ff7rt;
using namespace ff7rt::test;
using Microsoft::WRL::ComPtr;

constexpr UINT kWidth = 256, kHeight = 64, kPitch = 263;
constexpr UINT kColumns = kWidth + 5, kRows = kHeight + 3;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;

bool CheckUpdates(Gpu& gpu, std::string& error) {
  constexpr UINT frames = 512, cases = 10, header = cases * 16;
  struct Result {
    UINT age;
    float trust, red, blue;
  };
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRoot(gpu.device, 0, 1, 2, "water update", &error));
  ComPtr<ID3D12PipelineState> pipeline;
  pipeline.Attach(
      compute::MakePipeline(gpu.device, root.Get(), kWaterUpdateCS, sizeof(kWaterUpdateCS), "water update", &error));
  ComPtr<ID3D12Resource> cells;
  cells.Attach(gpu.Uav(header + frames * cases * sizeof(Result)));
  if (!pipeline || !cells) return false;
  water::MaterialClock clock;
  FrameClock presents;
  UINT errors = clock.Recent() ? 1 : 0;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootUnorderedAccessView(0, cells->GetGPUVirtualAddress());
    list->SetPipelineState(pipeline.Get());
    for (UINT f = 0; f < frames; ++f) {
      // Learn once, then shade with the last of one to three water draws.
      // Offset both stamps to cross the 24-bit wrap during the fade.
      for (UINT pass = 0; pass < 2; ++pass) {
        UINT stamp = clock.Stamp();
        if (pass) {
          for (UINT draw = 0; draw <= f % 3; ++draw) stamp = clock.Draw();
        }
        const UINT constants[] = {2 * f + pass, 0xfffeffu + stamp};
        list->SetComputeRoot32BitConstants(1, 2, constants, 0);
        list->Dispatch(1, 8, 1);
        compute::UavBarrier(list);
      }
      for (UINT shown = 0; shown <= f % 6; ++shown) {
        if (presents.AtPresent(f + 1)) clock.Tick();
      }
      if (clock.Stamp() != f + 2 || !clock.Recent()) ++errors;
    }
  });
  for (UINT gap = 2; gap <= 9; ++gap) {
    clock.Tick();
    if (clock.Recent() != (gap <= 8)) ++errors;
  }
  auto bytes = gpu.Read(cells.Get(), frames * cases * sizeof(Result), header);
  if (bytes.size() != frames * cases * sizeof(Result)) return false;
  for (UINT i = 0; i < cases; ++i) {
    UINT failed = 0;
    for (UINT f = 0; f < frames; ++f) {
      Result r;
      std::memcpy(&r, bytes.data() + (f * cases + i) * sizeof(r), sizeof(r));
      if (i >= 8) {
        const UINT age = i == 9 && f >= 360 ? f - 360 : f;
        const float t = std::clamp((static_cast<float>(age) - 240.f) / 240.f, 0.f, 1.f);
        const float trust = 1.f - t * t * (3.f - 2.f * t);
        if (r.age != age || !(std::abs(r.trust - trust) < .0001f && std::abs(r.red - trust) < .0001f && r.blue == 0))
          ++failed;
        continue;
      }
      // Stable, shifted plane, reversed normal, two faces alternating, slot
      // collision, legacy blend, one genuine refresh, contended replacement.
      const UINT since = i == 6 && f >= 16 ? f - 16 : f;
      UINT age = since < (i == 4 ? 16u : 480u) ? since : 0;
      if (i == 0 || i == 5) age = 0;
      if (i == 3) age = f % 2;
      const bool original = !since || i == 0 || i == 3;
      const float trust = original || !age ? 1.f : 0.f;
      // Legacy blends the square roots by 1/8 and quantizes to ten bits each frame.
      const float red = i == 5 ? std::pow(.875f, static_cast<float>(f)) : original ? trust : 0.f;
      const float blue = trust - red;
      const float tolerance = i == 5 ? .009f : .002f;
      const bool colour = std::abs(r.red - red * red) < tolerance && std::abs(r.blue - blue * blue) < tolerance;
      if (r.age != age || r.trust != trust || !colour) ++failed;
    }
    if (failed) std::printf("water update case %u: %u wrong frames\n", i, failed);
    errors += failed;
  }
  std::printf("Water updates: %u frames x %u cases, %u failures\n", frames, cases, errors);
  return errors == 0;
}

float Source(UINT x, UINT y, int c) {
  return c == 0 ? (x + 4) / 512.0f : c == 1 ? (y + 3) / 128.0f : c == 2 ? (x + y + 1) / 256.0f : 0.5f;
}

bool Run(Gpu& gpu, const std::vector<uint8_t>& shader, std::string& error) {
  constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  constexpr auto target = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr auto none = D3D12_RESOURCE_FLAG_NONE;
  std::vector<uint8_t> lit(16 * kColumns * kRows), z(lit.size());
  for (UINT y = 0; y < kRows; ++y) {
    for (UINT x = 0; x < kColumns; ++x) {
      const UINT index = 16 * (y * kColumns + x);
      // Two bright samples in a fractional footprint, one in front and one behind the hit.
      const bool foreign = y == 59 && (x == 100 || x == 101);
      const float rgb[] = {foreign ? 1000.f : Source(x, y, 0), Source(x, y, 1), Source(x, y, 2), 0.5f};
      const float depth = (foreign ? (x == 100 ? 2.f : .5f) : 1.f) / 1024;
      std::memcpy(lit.data() + index, rgb, sizeof(rgb));
      std::memcpy(z.data() + index, &depth, 4);
    }
  }

  ComPtr<ID3D12Resource> colour, depth, result, hits;
  colour.Attach(UploadTextureArray(gpu, kFormat, kColumns, kRows, 1, 1, {lit}, none, read));
  depth.Attach(UploadTextureArray(gpu, kFormat, kColumns, kRows, 1, 1, {z}, none, read));
  result.Attach(UploadTextureArray(gpu, kFormat, kWidth, kHeight, 1, 1, {std::vector<uint8_t>(kWidth * kHeight * 16)},
                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, target));
  hits.Attach(gpu.Uav(16 + kPitch * kHeight * 16));
  if (!colour || !depth || !result || !hits) return false;

  ComPtr<ID3D12DescriptorHeap> rtvs, srvs;
  D3D12_DESCRIPTOR_HEAP_DESC heap = {};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  heap.NumDescriptors = 1;
  if (FAILED(gpu.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtvs)))) return false;
  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateRenderTargetView(result.Get(), nullptr, rtv);
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = 2;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(gpu.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&srvs)))) return false;
  auto handle = srvs->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(colour.Get(), nullptr, handle);
  handle.ptr += gpu.device->GetDescriptorHandleIncrementSize(heap.Type);
  gpu.device->CreateShaderResourceView(depth.Get(), nullptr, handle);

  ComPtr<ID3D12RootSignature> cast, draw;
  cast.Attach(compute::MakeRoot(gpu.device, 0, 1, 0, "water hit", &error));
  const D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE, 0};
  constexpr auto pixel = D3D12_SHADER_VISIBILITY_PIXEL;
  const auto srv = compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, water_patch::kReflectSrvRegister,
                                     water_patch::kReflectSrvSpace, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel);
  draw.Attach(compute::MakeRootSignature(gpu.device, {compute::RootTable(&range, pixel), srv}, "water draw", &error));
  if (!cast || !draw) return false;
  ComPtr<ID3D12PipelineState> cs, ps;
  cs.Attach(
      compute::MakePipeline(gpu.device, cast.Get(), kWaterDetailCS, sizeof(kWaterDetailCS), "water cast", &error));
  D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {};
  p.pRootSignature = draw.Get();
  p.VS = {kSunVS, sizeof(kSunVS)};
  p.PS = {shader.data(), shader.size()};
  p.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  p.SampleMask = 0xFFFFFFFFu;
  p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  p.RasterizerState.DepthClipEnable = TRUE;
  p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  p.NumRenderTargets = 1;
  p.RTVFormats[0] = kFormat;
  p.SampleDesc.Count = 1;
  if (!cs || FAILED(gpu.device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&ps)))) return false;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetComputeRootSignature(cast.Get());
    list->SetComputeRootUnorderedAccessView(0, hits->GetGPUVirtualAddress());
    list->SetPipelineState(cs.Get());
    list->Dispatch(kWidth / 8, kHeight / 8, 1);
    compute::Transition(list, hits.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, read);

    ID3D12DescriptorHeap* heaps[] = {srvs.Get()};
    const D3D12_VIEWPORT viewport = {0, 0, kWidth, kHeight, 0, 1};
    const D3D12_RECT rect = {0, 0, kWidth, kHeight};
    list->SetDescriptorHeaps(1, heaps);
    list->SetGraphicsRootSignature(draw.Get());
    list->SetGraphicsRootDescriptorTable(0, srvs->GetGPUDescriptorHandleForHeapStart());
    list->SetGraphicsRootShaderResourceView(1, hits->GetGPUVirtualAddress());
    list->SetPipelineState(ps.Get());
    list->OMSetRenderTargets(1, &rtv, TRUE, nullptr);
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->DrawInstanced(3, 1, 0, 0);
  });

  const auto data = ReadTexture(gpu, result.Get(), target, 16);
  if (data.size() != kWidth * kHeight * 16) return false;
  uint32_t wrong = 0;
  float worst = 0;
  for (UINT y = 0; y < kHeight; ++y) {
    const UINT sample = y % 8;
    for (UINT x = 0; x < kWidth; ++x) {
      const float edge =
          std::min((std::min(x, kWidth - x - 1) + .5f) / kWidth, (std::min(y, kHeight - y - 1) + .5f) / kHeight);
      const float t = std::clamp(edge / .045f, 0.f, 1.f);
      const float strength = sample == 7 && x < 128 ? 0.f : sample == 6 ? 52.f : 63.f;
      const float w = std::round(strength * t * t * (3 - 2 * t)) / 64;
      float weight = sample == 5 ? w * (2 - 256 * (6.0f / 1030)) : sample >= 6 ? w : 0;
      constexpr float ray[] = {0.25f, 0.5f, 1.5f};
      for (int c = 0; c < 3; ++c) {
        float value = 4 * Source(260 - x, 66 - y, c);
        if (sample == 7 && x >= 128) {
          const float u = (kWidth - x - 0.25f) / kWidth;
          const float v = (kHeight - y) / float(kHeight);
          const float e = std::min({u, 1 - u, v, 1 - v});
          const float f = std::clamp(e / .045f, 0.f, 1.f);
          weight = std::round(strength * f * f * (3 - 2 * f)) / 64;
          const auto tap = [&](UINT sx, UINT sy) {
            if (sy == 59 && (sx == 100 || sx == 101)) return ray[c];
            return 4 * Source(sx, sy, c);
          };
          value = .375f * tap(260 - x, 66 - y) + .125f * tap(261 - x, 66 - y) + .375f * tap(260 - x, 67 - y) +
                  .125f * tap(261 - x, 67 - y);
        }
        const float expected = sample    ? ray[c] + (value - ray[c]) * weight
                               : x < 128 ? std::sqrt((2 + c) * Source(x, y, c) / 1024)
                                         : (2 + c) / 1024.f;
        float actual;
        std::memcpy(&actual, data.data() + 16 * (y * kWidth + x) + 4 * c, 4);
        const float delta = std::abs(expected - actual);
        worst = std::max(worst, delta);
        if (!(delta < 0.0001f) && wrong++ < 5)
          std::printf("pixel %u,%u.%d case %u expected %.6f got %.6f\n", x, y, c, sample, expected, actual);
      }
    }
  }
  std::printf("Water reflection: %u pixels, 13 cases, worst error %.7f, %u failed components\n", kWidth * kHeight,
              worst, wrong);
  return wrong == 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2 || argc > 3 || (argc == 3 && std::strcmp(argv[2], "--gbv") != 0)) return 2;
  const auto dir = std::filesystem::absolute(argv[1]);
  std::string error;
  ff7r::Dxc dxc;
  std::vector<uint8_t> shader;
  if (!dxc.Initialize(&dir, 1, &error) ||
      !ff7rt::water_patch::PatchReflect(dxc, kWaterDetailPS, sizeof(kWaterDetailPS), &shader, &error)) {
    std::printf("FAIL: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(argc == 3)) return 2;
  const bool ok = Run(gpu, shader, error) && CheckUpdates(gpu, error);
  const auto errors = gpu.DebugErrors();
  if (!ok || errors) {
    std::printf("FAIL: %s\n", error.c_str());
    return 1;
  }
  std::puts("PASS");
  return 0;
}
