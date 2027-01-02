// SPDX-License-Identifier: MIT

#include "reconstruction/glare.hpp"

#include <cmath>
#include <mutex>

#include "common/gpu_markers.hpp"
#include "gpu/compute.hpp"
#include "kReconstructedGlare.h"

namespace ff7rt::glare {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kSlots = 8;
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R11G11B10_FLOAT;
constexpr auto kCopy = D3D12_RESOURCE_STATE_COPY_SOURCE;
constexpr auto kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

struct Expansion {
  uint32_t width = 0, height = 0, block = 0;
  float scale = 0;
  uint64_t present = 0;
};

std::mutex g_mutex;
Expansion g_seen, g_prepared;
ComPtr<ID3D12RootSignature> g_root;
ComPtr<ID3D12PipelineState> g_pass;
ComPtr<ID3D12DescriptorHeap> g_heap;
ComPtr<ID3D12Resource> g_expanded;
ff7r::gpu::ResourcePool<2> g_uses;
bool g_failed = false;

// Create the heap on the evaluation list's device (ReShade's). The game's native list only does a copy.
bool Initialize(ID3D12Device* device, std::string* error) {
  constexpr D3D12_DESCRIPTOR_RANGE_FLAGS flags =
      D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
  const D3D12_DESCRIPTOR_RANGE1 read = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, flags, 0};
  const D3D12_DESCRIPTOR_RANGE1 write = {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, flags, 0};
  D3D12_STATIC_SAMPLER_DESC linear = {};
  linear.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
  linear.AddressU = linear.AddressV = linear.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
  linear.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  linear.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  g_root.Attach(compute::MakeRootSignature(
      device, {compute::RootTable(&read), compute::RootTable(&write), compute::RootConstants(0, 0, 4)},
      "reconstructed glare", error, D3D12_ROOT_SIGNATURE_FLAG_NONE, &linear));
  if (!g_root) return false;
  g_pass.Attach(compute::MakePipeline(device, g_root.Get(), kReconstructedGlare, sizeof(kReconstructedGlare),
                                      "reconstructed glare", error));
  if (!g_pass) return false;
  D3D12_DESCRIPTOR_HEAP_DESC desc = {};
  desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  desc.NumDescriptors = kSlots * 2;
  if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_heap)))) {
    *error = "could not allocate the glare views";
    return false;
  }
  return true;
}

bool Whole(const D3D12_RESOURCE_DESC& d) {
  return d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.DepthOrArraySize == 1 && d.MipLevels == 1 &&
         d.SampleDesc.Count == 1 && d.Format == kFormat;
}
}  // namespace

void Shutdown() {
  std::lock_guard lock(g_mutex);
  g_uses = {};
  g_seen = g_prepared = {};
  g_failed = false;
  g_expanded.Reset();
  g_heap.Reset();
  g_pass.Reset();
  g_root.Reset();
}

void Prepare(ID3D12GraphicsCommandList* list, ID3D12Resource* picture, uint32_t width, uint32_t height,
             uint64_t present, std::string* error) {
  std::lock_guard lock(g_mutex);
  g_prepared = {};
  if (g_failed || !list || !picture || !g_seen.width || present - g_seen.present > kSlots ||
      width != g_seen.width * 2 || height != g_seen.height * 2)
    return;
  const auto desc = picture->GetDesc();
  if (!Whole(desc) || desc.Width != width || desc.Height != height ||
      (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE))
    return;
  ComPtr<ID3D12Device> device;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) return;
  if (!g_heap && !Initialize(device.Get(), error)) {
    g_failed = true;
    return;
  }
  if (!g_expanded || g_expanded->GetDesc().Width != g_seen.width || g_expanded->GetDesc().Height != g_seen.height) {
    g_expanded.Reset();
    g_expanded.Attach(
        compute::MakeTexture(device.Get(), g_seen.width, g_seen.height, kFormat, kCopy, L"FF7RT reconstructed glare"));
    if (!g_expanded) return;
  }

  const uint32_t slot = g_uses.FreeDescriptor(kSlots);
  ff7r::gpu::MarkRecording recording;
  if (slot == kSlots || !g_uses.Pin(recording, list, picture, g_expanded.Get(), nullptr, slot)) return;
  const UINT step = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto cpu = g_heap->GetCPUDescriptorHandleForHeapStart();
  auto gpu = g_heap->GetGPUDescriptorHandleForHeapStart();
  cpu.ptr += 2 * slot * step;
  gpu.ptr += 2 * slot * step;
  device->CreateShaderResourceView(picture, nullptr, cpu);
  device->CreateUnorderedAccessView(g_expanded.Get(), nullptr, nullptr, {cpu.ptr + step});

  compute::Transition(list, picture, kWrite, kRead);
  compute::Transition(list, g_expanded.Get(), kCopy, kWrite);
  list->SetDescriptorHeaps(1, g_heap.GetAddressOf());
  list->SetComputeRootSignature(g_root.Get());
  list->SetPipelineState(g_pass.Get());
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootDescriptorTable(1, {gpu.ptr + step});
  const uint32_t grid[] = {g_seen.width / g_seen.block, g_seen.height / g_seen.block, g_seen.block};
  list->SetComputeRoot32BitConstants(2, 3, grid, 0);
  list->SetComputeRoot32BitConstants(2, 1, &g_seen.scale, 3);
  list->Dispatch((grid[0] + 7) / 8, (grid[1] + 7) / 8, 1);
  compute::Transition(list, g_expanded.Get(), kWrite, kCopy);
  compute::Transition(list, picture, kRead, kWrite);
  g_prepared = g_seen;
  g_prepared.present = present;
}

bool Expand(ID3D12GraphicsCommandList* list, ID3D12Resource* target, SourceSize source, float scale, uint64_t present) {
  if (!list || !target || !(scale > 0) || !std::isfinite(scale)) return false;
  const auto desc = target->GetDesc();
  if (!Whole(desc)) return false;
  // One thread writes a complete block of the expansion. Require the same ratio along both axes.
  const auto w = static_cast<uint32_t>(desc.Width), h = desc.Height;
  uint32_t block;
  if (w % 2 == 0 && h % 2 == 0 && source.width == w / 2 && source.height == h / 2) block = 2;
  else if (w % 3 == 0 && h % 3 == 0 && source.width == w / 3 * 2 && source.height == h / 3 * 2) block = 3;
  else return false;
  std::lock_guard lock(g_mutex);
  g_seen = {w, h, block, scale, present};
  const Expansion ready = g_prepared;
  g_prepared = {};
  if (ready.present != present || ready.width != w || ready.height != h || ready.block != block || ready.scale != scale)
    return false;

  // Keep both ends alive through the copy, including a resize between the two lists' completions.
  ff7r::gpu::MarkRecording recording;
  if (!g_uses.Pin(recording, list, g_expanded.Get(), target)) return false;
  compute::Transition(list, target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyResource(target, g_expanded.Get());
  compute::Transition(list, target, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
  return true;
}

}  // namespace ff7rt::glare
