// Runtime opacity textures for the calibrated foliage masks.
// SPDX-License-Identifier: MIT
#pragma once
#include <array>
#include <atomic>
#include <mutex>

#include "capture/leaf_shadow.hpp"
#include "gpu/compute.hpp"
#include "lighting/leaf_layout.h"

namespace ff7rt::leaf {
using Microsoft::WRL::ComPtr;
constexpr UINT kHead = FF7RT_LEAF_HEAD, kCorel = FF7RT_LEAF_BLADE_AT;
constexpr UINT kExtra = kHead + kCorel + FF7RT_LEAF_BLADE_BYTES;
constexpr UINT kPatterns = FF7RT_PATTERN_SLOTS * FF7RT_PATTERN_BYTES;
static_assert(kHead >= 4096 * 4 + 2 * 16 * 4 &&
              (kHead | kPatterns | kCorel | kExtra) % D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT == 0);
constexpr auto kType = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
constexpr auto kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr UINT kCapacity = 32768, kWidth = 10;
inline const D3D12_STATIC_SAMPLER_DESC sampler = [] {
  D3D12_STATIC_SAMPLER_DESC s{};
  s.Filter = D3D12_FILTER_ANISOTROPIC;
  s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
  s.MaxAnisotropy = 16;
  s.MaxLOD = D3D12_FLOAT32_MAX;
  s.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
  s.RegisterSpace = 97;
  return s;
}();
inline const D3D12_DESCRIPTOR_RANGE1 views[2] = {
    {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 97, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
    {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 97, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0}};
inline void Append(std::vector<D3D12_ROOT_PARAMETER1>& p) {
  p.push_back(compute::RootTable(&views[0]));
  p.push_back(compute::RootTable(&views[1]));
  p.push_back(compute::RootConstants(0, 97, 2));
}

// Updated by the lighting add-on outside the device callbacks. A zero
// cutoff means the visible surface uses dithering. Keep the ordinary
// camera test then, and continue to use the calibrated sun cutoff.
inline std::atomic<float> cutoff{};
struct Options {
  uint32_t levels;
  float threshold;
};
struct Storage {
  ComPtr<ID3D12Resource> texture[2];
  ComPtr<ID3D12DescriptorHeap> heap;
  ID3D12Device* device = nullptr;
  UINT step = 0;
  UINT requested = 0;
  std::atomic_uint available{0};
  Visible visible;  // serialized by the device descriptor mirror
  std::atomic_uint dropped_graphics{};
  std::atomic_uint failed{}, full{}, pending{};
  std::atomic_uint used[3]{}, missed[3]{}, transfers{0};
  D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT n) const {
    return {heap->GetCPUDescriptorHandleForHeapStart().ptr + size_t{step} * n};
  }
  D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT n) const {
    return {heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t{step} * n};
  }
  bool Enabled() const { return texture[1] != nullptr; }
  bool Open(ID3D12Device* d, bool enable = true) {
    device = d;
    if (enable) visible.Reset();
    step = d->GetDescriptorHandleIncrementSize(kType);
    D3D12_DESCRIPTOR_HEAP_DESC hd{kType, enable ? 2 + kCapacity : 2, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(d->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) return false;
    if (!enable) {
      D3D12_SHADER_RESOURCE_VIEW_DESC null_view{};
      null_view.Format = DXGI_FORMAT_R8_UNORM;
      null_view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      null_view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      null_view.Texture2D.MipLevels = 1;
      for (UINT i = 0; i < 2; ++i) d->CreateShaderResourceView(nullptr, &null_view, Cpu(i));
      return true;
    }
    D3D12_HEAP_PROPERTIES def{D3D12_HEAP_TYPE_DEFAULT};
    for (UINT i = 0; i < 2; ++i) {
      D3D12_RESOURCE_DESC desc{};
      desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      desc.Width = desc.Height = i ? 512 : 2048;
      desc.DepthOrArraySize = 1;
      desc.MipLevels = i ? 10 : 12;
      desc.Format = DXGI_FORMAT_R8_UNORM;
      desc.SampleDesc.Count = 1;
      if (FAILED(
              d->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &desc, kRead, nullptr, IID_PPV_ARGS(&texture[i]))))
        return false;
      d->CreateShaderResourceView(texture[i].Get(), nullptr, Cpu(i));
    }
    return true;
  }
  void Publish(ID3D12GraphicsCommandList* list, ID3D12Resource* buffer, uint64_t start,
               UINT upload = FF7RT_LEAF_LEVELS) {
    // Source is already COPY_SOURCE. The 512 and 2048 chains share no storage.
    for (UINT bank = 0; bank < 2; bank++) {
      const UINT dirty = (upload >> (16 * bank)) & 0xfff;
      if (!dirty) continue;
      auto* dst = texture[bank].Get();
      compute::Transition(list, dst, kRead, D3D12_RESOURCE_STATE_COPY_DEST);
      uint64_t offset = start + kHead + (bank ? kCorel : 0);
      const UINT top = bank ? 9 : 11;
      for (UINT l = 0; l <= top; l++) {
        const UINT n = 1u << l, pitch = (std::max)(256u, n);
        D3D12_TEXTURE_COPY_LOCATION to{dst, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        to.SubresourceIndex = top - l;
        D3D12_TEXTURE_COPY_LOCATION from{buffer, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        from.PlacedFootprint = {offset, {DXGI_FORMAT_R8_UNORM, n, n, 1, pitch}};
        if (dirty & (1u << l)) list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        offset += (std::max)(512u, pitch * n);
      }
      compute::Transition(list, dst, D3D12_RESOURCE_STATE_COPY_DEST, kRead);
    }
    ++transfers;
  }
  void Release() {
    visible.entries.clear();
    for (auto& value : used) value = 0;
    for (auto& value : missed) value = 0;
    visible.used = transfers = dropped_graphics = failed = full = pending = 0;
    for (auto& t : texture) t.Reset();
    heap.Reset();
    device = nullptr;
    step = 0;
    requested = 0;
    available = 0;
  }
};
inline Storage cache;
struct Data {
  Shadow* shadow = nullptr;
  uint32_t blocked = 0;
  ID3D12DescriptorHeap* heap[2]{};
  UINT count = 0;
  void* state = nullptr;
  void (*restore)(ID3D12GraphicsCommandList*, void*, bool) = nullptr;
};
inline thread_local Data* context = nullptr;
struct Pass {
  ID3D12GraphicsCommandList* list;
  UINT indices[kWidth]{};
  bool changed = false;
  bool pixel = false;
  explicit Pass(ID3D12GraphicsCommandList* l) : list(l) {}
  Pass(const Pass&) = delete;
  Pass& operator=(const Pass&) = delete;
  template <size_t N>
  void Bind(UINT kind, const D3D12_GPU_DESCRIPTOR_HANDLE (&tables)[N], UINT root, bool have_positions) {
    static_assert(N > 0 && N <= kWidth);
    pixel = kind == 2;
    const auto depth = tables[0];
    const bool ok = have_positions && Try(tables, static_cast<UINT>(N), kind == 1);
    const Options options{ok ? cache.available.load() : 0, cutoff.load()};
    ++(ok ? cache.used : cache.missed)[kind];
    if (pixel) {
      list->SetGraphicsRootDescriptorTable(root, ok ? cache.Gpu(0) : depth);
      list->SetGraphicsRootDescriptorTable(root + 1, ok ? cache.Gpu(1) : depth);
      list->SetGraphicsRoot32BitConstants(root + 2, 2, &options, 0);
    } else {
      list->SetComputeRootDescriptorTable(root, ok ? cache.Gpu(0) : depth);
      list->SetComputeRootDescriptorTable(root + 1, ok ? cache.Gpu(1) : depth);
      list->SetComputeRoot32BitConstants(root + 2, 2, &options, 0);
    }
  }
  bool Try(const D3D12_GPU_DESCRIPTOR_HANDLE* tables, UINT count, bool uav) {
    if (!cache.available.load()) {
      ++cache.pending;
      return false;
    }
    if (!context || context->blocked || !context->shadow || !context->count || !cache.heap ||
        context->shadow->dev != cache.device || count > kWidth) {
      ++cache.failed;
      return false;
    }
    uint32_t at = 0;
    auto* shadow = context->shadow;
    const auto issue =
        shadow->Transfer(context->heap[0], tables, count, uav, cache.Cpu(2), cache.visible, kCapacity, indices, at);
    if (issue != Issue::ok) {
      if (issue == Issue::noSpace) ++cache.full;
      ++cache.failed;
      return false;
    }
    changed = true;
    ID3D12DescriptorHeap* owned[] = {cache.heap.Get()};
    list->SetDescriptorHeaps(1, owned);
    return true;
  }
  D3D12_GPU_DESCRIPTOR_HANDLE Use(UINT i, D3D12_GPU_DESCRIPTOR_HANDLE original) const {
    return changed ? cache.Gpu(2 + indices[i]) : original;
  }
  void Finish() {
    if (!changed) return;
    list->SetDescriptorHeaps(context->count, context->heap);
    context->restore(list, context->state, pixel);
    changed = false;
  }
  ~Pass() { Finish(); }
};
}  // namespace ff7rt::leaf
