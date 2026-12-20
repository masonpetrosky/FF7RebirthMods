// Fixture-free sun, local shadow and AO checks for fit_seen_test's wall. We run the
// compute versions of the same HLSL with the constants packed by the in-game code.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <cmath>

#include "compute.hpp"
#include "gpu.hpp"
#include "kAoTrace.h"
#include "kLocalVisibility.h"
#include "kSunVisibility.h"
#include "screen_pass.hpp"
#include "textures.hpp"

namespace ff7rt::test {

inline void CheckLighting(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                          ID3D12Resource* view, D3D12_GPU_VIRTUAL_ADDRESS clear, D3D12_GPU_VIRTUAL_ADDRESS blocked) {
  using Microsoft::WRL::ComPtr;
  using screen::Kind;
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
      uint32_t constants[screen::kConstants];
      screen::PackConstants(in, constants);
      constants[4] = width;
      for (auto tlas : {clear, blocked, clear}) {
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
        const std::string label = std::string(name) + (soft ? " RR" : " hard") + (tlas == clear ? " open" : " blocked");
        if (kind == Kind::kAo) {
          double sum = 0;
          bool valid = true;
          for (float a : gpu.ReadArray<float>(out.Get(), pixels)) {
            valid &= std::isfinite(a) && a >= 0 && a <= 1;
            sum += a;
          }
          const double mean = sum / pixels;
          check(valid && (tlas == clear ? mean > 0.999 : mean < 0.08), label + " mean " + std::to_string(mean));
        } else {
          size_t wrong = 0;
          for (auto v : gpu.ReadArray<uint32_t>(out.Get(), pixels)) wrong += v != (tlas == clear ? 255u : 0u);
          check(wrong == 0, label + " unexpected visibility for " + std::to_string(wrong) + " pixels");
        }
      }
    }
  };
  test(Kind::kSun, kSunVisibility, "sun shadow");
  test(Kind::kLocal, kLocalVisibility, "local shadow");
  test(Kind::kAo, kAoTrace, "ambient occlusion");
}

}  // namespace ff7rt::test
