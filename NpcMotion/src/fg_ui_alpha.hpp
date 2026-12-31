// The HDR UI pass shared by the Streamline hooks and the offline D3D12 test.
// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <mutex>

#include "common/gpu_markers.hpp"
#include "dlss_fg.hpp"
#include "kFgExtractUIAlpha.h"

namespace npcmotion::dlss_fg {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kUiAlphaRingSize = ff7r::gpu::Completion::kSlots;
constexpr uint32_t kUiAlphaSources = 3;                        // CompositeSDRTexture, the UI, the scene
constexpr uint32_t kUiAlphaDescriptors = kUiAlphaSources + 1;  // and the UAV

// A texture the pass reads, in the state the game's list has it in there.
struct UiAlphaSource {
  ID3D12Resource* texture = nullptr;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
};

// A wrapped command list and an unwrapped texture may expose different
// ID3D12Device pointers. Their native device must share the same private data.
// Use a short-lived token only on that slow path, under the pass mutex.
inline bool SameUiDevice(ID3D12Device* device, ID3D12Device* owner) {
  if (!device || !owner) return false;
  if (device == owner) return true;
  static constexpr GUID key{0xae79ef09, 0xd348, 0x4b41, {0xa2, 0xe7, 0xba, 0x46, 0x72, 0xcc, 0xd5, 0x06}};
  UINT size = sizeof(device);
  if (FAILED(device->SetPrivateData(key, size, &device))) return false;
  ID3D12Device* token = nullptr;
  const auto result = owner->GetPrivateData(key, &size, &token);
  device->SetPrivateData(key, 0, nullptr);
  return SUCCEEDED(result) && size == sizeof(token) && token == device;
}

struct UiAlphaPass {
  BeginDispatchFn begin_dispatch = nullptr;
  EndDispatchFn end_dispatch = nullptr;
  std::mutex mutex;
  ID3D12Device* device = nullptr;  // non-owning identity check
  ComPtr<ID3D12RootSignature> root_sig;
  ComPtr<ID3D12PipelineState> pso;
  ComPtr<ID3D12DescriptorHeap> heap;  // kUiAlphaDescriptors per slot
  uint32_t desc_inc = 0;
  ComPtr<ID3D12Resource> ring[kUiAlphaRingSize];
  D3D12_RESOURCE_STATES ring_state[kUiAlphaRingSize] = {};
  uint32_t width = 0;
  uint32_t height = 0;
  ff7r::gpu::Markers markers;
  struct Use {
    ComPtr<ID3D12Resource> output, sdr, ui, scene;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    bool until_present = false;
  } uses[kUiAlphaRingSize];

  void Presented() {
    std::lock_guard lock(mutex);
    markers.Poll();
    for (uint32_t i = 0; i < kUiAlphaRingSize; ++i) {
      uses[i].until_present = false;
      if (!markers.progress.pending[i]) uses[i] = {};
    }
  }

  void Shutdown() {
    Reset();
    markers = {};
    for (auto& use : uses) use = {};
  }
  bool failed = false;

  void Reset() {
    for (auto& r : ring) r.Reset();
    heap.Reset();
    pso.Reset();
    root_sig.Reset();
    device = nullptr;
    width = height = 0;
    failed = false;
  }

  bool Ensure(ID3D12Device* dev, uint32_t w, uint32_t h) {
    if (failed && device == dev && width == w && height == h) return false;
    if (device == dev && width == w && height == h && pso && ring[0]) return true;
    Reset();
    device = dev;
    width = w;
    height = h;

    // Root signature: [0] 4 root constants (b0), [1] descriptor table (SRVs t0-t2, UAV u0).
    D3D12_DESCRIPTOR_RANGE ranges[2] = {};
    ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    ranges[0].NumDescriptors = kUiAlphaSources;
    ranges[0].BaseShaderRegister = 0;
    ranges[0].OffsetInDescriptorsFromTableStart = 0;
    ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    ranges[1].NumDescriptors = 1;
    ranges[1].BaseShaderRegister = 0;
    ranges[1].OffsetInDescriptorsFromTableStart = kUiAlphaSources;

    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants = {0, 0, 4};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {2, ranges};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc = {};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;

    ComPtr<ID3DBlob> sig_blob, err_blob;
    if (FAILED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig_blob, &err_blob)) ||
        FAILED(dev->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
                                        IID_PPV_ARGS(&root_sig)))) {
      failed = true;
      return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc = {};
    pso_desc.pRootSignature = root_sig.Get();
    pso_desc.CS = {kFgExtractUIAlpha, sizeof(kFgExtractUIAlpha)};
    if (FAILED(dev->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso)))) {
      failed = true;
      return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC hd = {};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kUiAlphaRingSize * kUiAlphaDescriptors;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
      failed = true;
      return false;
    }
    desc_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd = {};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rd.Width = w;
    rd.Height = h;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_R8_UNORM;
    rd.SampleDesc.Count = 1;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    for (uint32_t i = 0; i < kUiAlphaRingSize; ++i) {
      if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                              IID_PPV_ARGS(&ring[i])))) {
        failed = true;
        return false;
      }
      ring_state[i] = D3D12_RESOURCE_STATE_COMMON;

      D3D12_CPU_DESCRIPTOR_HANDLE uav_cpu = heap->GetCPUDescriptorHandleForHeapStart();
      uav_cpu.ptr += static_cast<SIZE_T>(i * kUiAlphaDescriptors + kUiAlphaSources) * desc_inc;
      D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {};
      uav.Format = DXGI_FORMAT_R8_UNORM;
      uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      dev->CreateUnorderedAccessView(ring[i].Get(), nullptr, &uav, uav_cpu);
    }
    return true;
  }

  // With the HDR10 UI and the scene without it (both or neither) the opacity is the one for mixing in their codes.
  ID3D12Resource* Dispatch(void* cmd_in, ID3D12Resource* ui_sdr, DXGI_FORMAT sdr_fmt, D3D12_RESOURCE_STATES sdr_state,
                           uint32_t w, uint32_t h, uint32_t invert_alpha, UiAlphaSource ui = {},
                           UiAlphaSource scene = {}, bool until_present = false) {
    std::lock_guard lock(mutex);
    ComPtr<ID3D12GraphicsCommandList> held;
    if (begin_dispatch) held.Attach(static_cast<ID3D12GraphicsCommandList*>(begin_dispatch(cmd_in)));
    auto* cmd = begin_dispatch ? held.Get() : static_cast<ID3D12GraphicsCommandList*>(cmd_in);
    struct Guard {
      EndDispatchFn end;
      void* in_ptr;
      void* raw_ptr;
      bool ran = false;
      ~Guard() {
        if (end) end(in_ptr, ran ? raw_ptr : nullptr);
      }
    } guard{end_dispatch, cmd_in, cmd, false};
    if (!cmd) return nullptr;
    ComPtr<ID3D12Device> dev;
    if (FAILED(cmd->GetDevice(IID_PPV_ARGS(&dev))) || !dev) return nullptr;
    for (auto* source : {ui_sdr, ui.texture, scene.texture}) {
      ComPtr<ID3D12Device> owner;
      if (source && (FAILED(source->GetDevice(IID_PPV_ARGS(&owner))) || !SameUiDevice(dev.Get(), owner.Get())))
        return nullptr;
    }
    markers.Poll();
    if (device && device != dev.Get()) {
      if (markers.progress.outstanding) return nullptr;
      for (const auto& use : uses)
        if (use.until_present) return nullptr;
      Shutdown();
    }
    const auto next = markers.progress.Next();
    if (!next) return nullptr;
    const uint32_t idx = (next - 1) % kUiAlphaRingSize;
    if (uses[idx].until_present || !Ensure(dev.Get(), w, h)) return nullptr;
    ff7r::gpu::MarkRecording recording;
    if (!recording.Begin(markers, cmd)) return nullptr;
    ID3D12Resource* dst = ring[idx].Get();
    uses[idx] = {dst, ui_sdr, ui.texture, scene.texture, root_sig, pso, heap, until_present};

    // This slot's SRVs: CompositeSDRTexture and, for the HDR10 mix, the UI and the scene (else null views).
    const bool hdr_mix = ui.texture && scene.texture;
    if (!hdr_mix) ui = scene = {};
    const UiAlphaSource sources[kUiAlphaSources] = {{ui_sdr, sdr_state}, ui, scene};
    DXGI_FORMAT srv_fmt = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (sdr_fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS || sdr_fmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
        sdr_fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
      srv_fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu = heap->GetCPUDescriptorHandleForHeapStart();
    srv_cpu.ptr += static_cast<SIZE_T>(idx * kUiAlphaDescriptors) * desc_inc;
    for (uint32_t i = 0; i < kUiAlphaSources; ++i, srv_cpu.ptr += desc_inc) {
      D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
      srv.Format = i == 0 ? srv_fmt : DXGI_FORMAT_R10G10B10A2_UNORM;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MipLevels = 1;
      dev->CreateShaderResourceView(sources[i].texture, &srv, srv_cpu);
    }

    // Transition the sources -> NON_PIXEL_SHADER_RESOURCE (where needed) and dst -> UNORDERED_ACCESS.
    D3D12_RESOURCE_BARRIER pre[kUiAlphaSources + 1] = {}, post[kUiAlphaSources + 1] = {};
    uint32_t pre_n = 0, post_n = 0;
    for (const UiAlphaSource& source : sources) {
      if (!source.texture || (source.state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0) continue;
      pre[pre_n].Type = post[post_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[pre_n++].Transition = {source.texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, source.state,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
      post[post_n++].Transition = {source.texture, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, source.state};
    }
    if (ring_state[idx] != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
      pre[pre_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      pre[pre_n].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, ring_state[idx],
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
      ++pre_n;
    }
    if (pre_n > 0) cmd->ResourceBarrier(pre_n, pre);

    ID3D12DescriptorHeap* heaps[1] = {heap.Get()};
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetComputeRootSignature(root_sig.Get());
    cmd->SetPipelineState(pso.Get());
    const uint32_t constants[4] = {w, h, invert_alpha, hdr_mix ? 1u : 0u};
    cmd->SetComputeRoot32BitConstants(0, 4, constants, 0);
    D3D12_GPU_DESCRIPTOR_HANDLE table_gpu = heap->GetGPUDescriptorHandleForHeapStart();
    table_gpu.ptr += static_cast<UINT64>(idx * kUiAlphaDescriptors) * desc_inc;
    cmd->SetComputeRootDescriptorTable(1, table_gpu);
    cmd->Dispatch((w + 7) / 8, (h + 7) / 8, 1);

    // Transition dst -> NON_PIXEL_SHADER_RESOURCE for Streamline; the sources go back to the game's states.
    post[post_n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[post_n++].Transition = {dst, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    cmd->ResourceBarrier(post_n, post);
    ring_state[idx] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    guard.ran = true;
    return dst;
  }
};

}  // namespace npcmotion::dlss_fg
