// Save only descriptors in CPU-only heaps as the game writes them.
// SPDX-License-Identifier: MIT
#pragma once
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "leaf_book.hpp"

namespace ff7rt::leaf {
// A visible slot is assigned once for this device. A command list may be submitted
// again after it finishes, or reset without ever running. Neither case can
// change a recorded table. Only versions actually bound by a lighting pass need
// visible slots. Capacity exhaustion leaves the game tables in place.
struct Visible {
  struct Entry {
    uint64_t version = 0;
    UINT index = 0;
  };
  std::vector<Entry> entries;
  std::atomic_uint used{0};  // also read by the statistics log
  void Reset() {
    entries.assign(Book<>::slots, {});
    used = 0;
  }
};
struct Shadow {
  static constexpr D3D12_DESCRIPTOR_HEAP_TYPE type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  using Cpu = D3D12_CPU_DESCRIPTOR_HANDLE;
  using Gpu = D3D12_GPU_DESCRIPTOR_HANDLE;
  ID3D12Device* dev = nullptr;
  uint32_t step = 0;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> owned;
  Book<> book;
  std::mutex lock;
  // Use a number stored on each live heap. A new object can recycle both the address and the handle range.
  // No extra COM reference to the heap and no callback when the game eventually releases it.
  static constexpr GUID key = {0x99e27853, 0xf59a, 0x45ef, {0xa6, 0x72, 0x91, 0xde, 0x80, 0xb3, 0xa9, 0x52}};
  uint32_t next = 0;

  bool Start(ID3D12Device* device) {
    dev = device;
    step = dev->GetDescriptorHandleIncrementSize(type);
    D3D12_DESCRIPTOR_HEAP_DESC info{type, Book<>::slots, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (!step || FAILED(dev->CreateDescriptorHeap(&info, IID_PPV_ARGS(&owned)))) {
      book.Disable();
      return false;
    }
    return true;
  }
  uint32_t Name(ID3D12DescriptorHeap* heap, bool make) {
    uint32_t value = 0;
    UINT bytes = sizeof(value);
    if (SUCCEEDED(heap->GetPrivateData(key, &bytes, &value)) && bytes == sizeof(value) && value) return value;
    if (!make || next == UINT32_MAX) return 0;
    value = ++next;
    if (FAILED(heap->SetPrivateData(key, sizeof(value), &value))) return 0;
    return value;
  }
  Cpu At(uint32_t slot) const { return {owned->GetCPUDescriptorHandleForHeapStart().ptr + uint64_t{step} * slot}; }
  // Only at the end of Create*View, while this descriptor is known to exist and to contain this exact view.
  void Written(ID3D12DescriptorHeap* heap, uint32_t at, uint32_t count, uint64_t first, ViewKind kind) {
    const auto desc = heap->GetDesc();
    if (desc.Type != type) return;
    if (!first || at > desc.NumDescriptors || count > desc.NumDescriptors - at) {
      book.Disable();
      return;
    }
    if (desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) {
      // No CPU-readable original for direct writes into a shader-visible heap.
      if (auto id = Name(heap, false)) book.Publish(id, at, count, 0, step);
      return;
    }
    auto handle = heap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < count; i++) {
      Cpu src{handle.ptr + uint64_t{step} * (at + i)};
      book.Write(first + uint64_t{step} * i, kind,
                 [&](uint32_t slot) { dev->CopyDescriptorsSimple(1, At(slot), src, type); });
    }
  }
  Issue Transfer(ID3D12DescriptorHeap* heap, const Gpu* tables, uint32_t count, bool lastUav, Cpu dst, Visible& visible,
                 UINT capacity, UINT* indices, uint32_t& failed) {
    const std::lock_guard guard(lock);
    if (!owned || !book.Available()) return Issue::noSpace;
    if (!heap || !count || count > 10) return Issue::badTable;
    const auto desc = heap->GetDesc();
    if (desc.Type != type || !(desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) return Issue::differentHeap;
    const auto start = heap->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto id = Name(heap, false);
    if (!id) return Issue::unknownCopy;
    if (!indices || visible.entries.size() != Book<>::slots || visible.used > capacity) return Issue::noSpace;
    uint32_t slots[10]{};
    uint64_t versions[10]{};
    UINT needed = 0;
    for (uint32_t i = 0; i < count; i++) {
      failed = i;
      if (!tables[i].ptr) return Issue::badTable;
      const uint64_t offset = tables[i].ptr - start;
      if (offset % step || offset / step >= desc.NumDescriptors) return Issue::differentHeap;
      auto reason = book.Lookup(id, static_cast<uint32_t>(offset / step),
                                lastUav && i + 1 == count ? ViewKind::uav : ViewKind::srv, slots[i], &versions[i]);
      if (reason != Issue::ok) return reason;
      bool fresh = visible.entries[slots[i]].version != versions[i];
      for (UINT j = 0; j < i; ++j)
        if (slots[j] == slots[i]) fresh = false;
      if (fresh) ++needed;
    }
    // Validate the whole pass before writing. Two inputs may refer to the
    // same source (for instance a missing motion texture falls back to depth).
    if (needed > capacity - visible.used) return Issue::noSpace;
    for (UINT i = 0; i < count; ++i) {
      auto& entry = visible.entries[slots[i]];
      if (entry.version != versions[i]) {
        entry = {versions[i], visible.used++};
        const Cpu out{dst.ptr + static_cast<SIZE_T>(step) * entry.index};
        dev->CopyDescriptorsSimple(1, out, At(slots[i]), type);
      }
      indices[i] = entry.index;
    }
    return Issue::ok;
  }
};
}  // namespace ff7rt::leaf
