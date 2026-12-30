// Corel pickup experiment. Only compiled in the development trial.
// SPDX-License-Identifier: MIT
#pragma once
#include <d3d12.h>
#include <wrl/client.h>

#include <mutex>

#include "kMarkerTrial.h"

namespace marker_trial {
using Microsoft::WRL::ComPtr;
constexpr UINT width = 1920, height = 1152, x = 1536, y = 640;
constexpr UINT64 bytes = UINT64(width) * height * 4;
struct Trial {
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12Resource> data;
  bool failed = false, first = true;

  bool Init(ID3D12GraphicsCommandList* list) {
    if (failed) return false;
    if (pipeline) return true;
    failed = true;
    ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return false;
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 4};
    D3D12_ROOT_SIGNATURE_DESC desc{2, params};
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) ||
        FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root))))
      return false;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = 1024 + 2 * bytes;
    buffer.Height = buffer.SampleDesc.Count = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    buffer.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON,
                                               nullptr, IID_PPV_ARGS(&data))))
      return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root.Get();
    pso.CS = {kMarkerTrial, sizeof(kMarkerTrial)};
    failed = FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline)));
    return !failed;
  }

  void Run(ID3D12GraphicsCommandList* list, ID3D12Resource* tex, D3D12_RESOURCE_STATES state, bool slate) {
    D3D12_BOX box{x, y, 0, x + width, y + height, 1};
    D3D12_TEXTURE_COPY_LOCATION image{};
    image.pResource = tex;
    image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION memory{};
    memory.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    memory.pResource = data.Get();
    memory.PlacedFootprint = {1024 + (slate ? 0 : bytes), {tex->GetDesc().Format, width, height, 1, width * 4}};
    auto transition = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
      D3D12_RESOURCE_BARRIER b{};
      b.Transition = {res, 0, from, to};
      list->ResourceBarrier(1, &b);
    };
    transition(tex, state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(data.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list->CopyTextureRegion(&memory, 0, 0, 0, &image, &box);
    transition(data.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pipeline.Get());
    list->SetComputeRootUnorderedAccessView(0, data->GetGPUVirtualAddress());
    auto step = [&](UINT op, UINT nx = 1, UINT ny = 1, UINT nz = 1) {
      const UINT constants[] = {op, width, height, first ? 1u : 0u};
      list->SetComputeRoot32BitConstants(1, 4, constants, 0);
      list->Dispatch(nx, ny, nz);
      D3D12_RESOURCE_BARRIER b{};
      b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      b.UAV.pResource = data.Get();
      list->ResourceBarrier(1, &b);
    };
    if (slate) {
      step(0);
      step(1, width / 16, height / 16);
      step(2);
      step(3, 4, 30, 16);
      first = false;
    } else {
      step(4, 4, 30, 16);
      step(5);
    }
    transition(data.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(tex, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    memory.PlacedFootprint.Offset = 1024 + bytes;
    list->CopyTextureRegion(&image, x, y, 0, &memory, nullptr);
    transition(tex, D3D12_RESOURCE_STATE_COPY_DEST, state);
    transition(data.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
  }
};
inline Trial trial;
inline std::mutex lock;
}  // namespace marker_trial
