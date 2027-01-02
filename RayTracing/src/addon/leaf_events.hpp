// Only this translation layer knows the ReShade event types.
// SPDX-License-Identifier: MIT
#pragma once
#include <reshade.hpp>

#include "capture/leaf_shadow.hpp"
#include "common/recent.hpp"

namespace ff7rt::leaf {
struct __declspec(uuid("347d7618-ec93-44fc-81db-934179a82b94")) Mirror : Shadow {
  using Device = reshade::api::device;
  using Table = reshade::api::descriptor_table;
  using Type = reshade::api::descriptor_type;
  using Update = reshade::api::descriptor_table_update;
  using Copy = reshade::api::descriptor_table_copy;
  using Data = ff7r::OwnData<Mirror>;
  static void Attach(Device* dev) {
    if (dev->get_api() != reshade::api::device_api::d3d12) return;
    Data::Create(dev)->Start(reinterpret_cast<ID3D12Device*>(dev->get_native()));
  }
  static void Detach(Device* dev) {
    if (dev->get_api() == reshade::api::device_api::d3d12) Data::Destroy(dev);
  }
  static ID3D12DescriptorHeap* Heap(Device* dev, uint64_t table, uint32_t& at) {
    reshade::api::descriptor_heap heap{};
    if (!table) return nullptr;
    dev->get_descriptor_heap_offset(Table{table}, 0, 0, &heap, &at);
    return reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle);
  }
  static bool Writes(Device* dev, uint32_t n, const Update* updates) {
    auto* p = Data::Of(dev);
    if (!p || !n) return false;
    const std::lock_guard guard(p->lock);
    if (!p->book.Available()) return false;
    for (uint32_t i = 0; i < n; i++) {
      const auto& u = updates[i];
      if (!u.count || u.type == Type::sampler) continue;
      uint32_t at = 0;
      const uint64_t table = u.table.handle + (uint64_t{u.binding} + u.array_offset) * p->step;
      auto* heap = Heap(dev, table, at);
      if (!heap) {
        p->book.Disable();
        break;
      }
      // Texture and buffer SRVs have different types. All bindings of these passes are textures.
      const auto kind = u.type == Type::shader_resource_view    ? ViewKind::srv
                        : u.type == Type::unordered_access_view ? ViewKind::uav
                                                                : ViewKind::absent;
      p->Written(heap, at, u.count, table, kind);
    }
    return false;
  }
  static bool Copies(Device* dev, uint32_t n, const Copy* copies) {
    auto* p = Data::Of(dev);
    if (!p || !n) return false;
    const std::lock_guard guard(p->lock);
    if (!p->book.Available()) return false;
    uint32_t id = 0, at = 0, left = 0;
    uint64_t nextTable = 0;
    const uint32_t step = p->step;
    ID3D12DescriptorHeap* scratch = nullptr;
    for (uint32_t i = 0; i < n; i++) {
      const auto& c = copies[i];
      if (!c.count) continue;
      const uint64_t dest = c.dest_table.handle + (uint64_t{c.dest_binding} + c.dest_array_offset) * step;
      if (!dest || dest != nextTable || c.count > left) {
        auto* heap = Heap(dev, dest, at);
        if (!heap) {
          p->book.Disable();
          break;
        }
        const auto desc = heap->GetDesc();
        if (desc.Type != type) return false;  // D3D12 copies one heap type per call
        if (at > desc.NumDescriptors || c.count > desc.NumDescriptors - at) {
          p->book.Disable();
          break;
        }
        left = desc.NumDescriptors - at;
        const bool visible = (desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0;
        scratch = visible ? nullptr : heap;
        id = visible ? p->Name(heap, true) : 0;
        if (visible && !id) {
          p->book.Disable();
          break;
        }
      }
      if (scratch) {
        // A CPU-to-CPU copy is not a view creation. Invalidate the former contents of this slot.
        p->Written(scratch, at, c.count, dest, ViewKind::absent);
      } else {
        const uint64_t source = c.source_table.handle + (uint64_t{c.source_binding} + c.source_array_offset) * step;
        p->book.Publish(id, at, c.count, source, step);
      }
      nextTable = dest + uint64_t{step} * c.count;
      left -= c.count;
      at += c.count;
    }
    return false;
  }
};
}  // namespace ff7rt::leaf
