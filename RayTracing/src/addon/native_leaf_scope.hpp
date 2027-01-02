// Restore both D3D12 pipelines when a draw or dispatch borrows the foliage view heap.
// SPDX-License-Identifier: MIT
#pragma once
#include "addon/addon_bindings.hpp"
#include "addon/leaf_events.hpp"
#include "capture/native_leaf.hpp"

namespace ff7rt::addon {
struct LeafScope {
  leaf::Data here{};
  leaf::Data* prev = leaf::context;
  CommandListData* saved = nullptr;
  uint64_t old = 0;
  LeafScope(device* dev, CommandListData& data, bool composite = false) {
    leaf::context = &here;
    if (!leaf::cache.available.load()) return;
    ID3D12DescriptorHeap* active[2]{};
    bool seen_views = false;
    for (auto* state : {&data.compute, &data.graphics}) {
      for (size_t position = 0; position < state->tables.size(); ++position) {
        const auto table = state->tables[position];
        if (!table.handle) continue;
        auto* heap = HeapOf(dev, table.handle);
        if (!heap) {
          here.blocked = 2;
          return;
        }
        auto type = heap->GetDesc().Type;
        if (type != leaf::kType && type != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
          here.blocked = 3;
          return;
        }
        int index = type == leaf::kType ? 0 : 1;
        if (active[index] && active[index] != heap) {
          // Direct3D 12 invalidates tables on heap changes. A graphics table outside the composite's
          // current view heap cannot be used before another bind. Never restore such a table to this heap.
          // In particular, do not skip a stale entry in the current compute state or guess about samplers.
          if (composite && seen_views && index == 0 && state == &data.graphics && position < 64) {
            old |= uint64_t{1} << position;
            continue;
          }
          here.blocked = 4 + index;
          return;
        }
        if (state == &data.compute && index == 0) seen_views = true;
        active[index] = heap;
      }
    }
    if (!active[0]) {
      here.blocked = 6;
      return;
    }
    here.heap[0] = active[0];
    here.heap[1] = active[1];
    here.count = active[1] ? 2 : 1;
    saved = &data;
    here.state = this;
    here.shadow = leaf::Mirror::Data::Of(dev);
    here.restore = [](ID3D12GraphicsCommandList* list, void* state, bool graphics) {
      auto& scope = *static_cast<LeafScope*>(state);
      auto& data = *scope.saved;
      // The caller restores its pass. Restore tables for the other pipeline here.
      auto& b = graphics ? data.compute : data.graphics;
      if (!b.layout.handle) return;
      for (UINT i = 0; i < b.tables.size(); i++)
        if (auto h = b.tables[i].handle) {
          if (!graphics && i < 64 && ((scope.old >> i) & 1u)) {
            // All current composite tables were verified in Shadow::Transfer before the heap was changed.
            b.tables[i].handle = 0;
            scope.old &= ~(uint64_t{1} << i);
            ++leaf::cache.dropped_graphics;
            continue;
          }
          if (graphics) list->SetComputeRootDescriptorTable(i, {h});
          else list->SetGraphicsRootDescriptorTable(i, {h});
        }
    };
  }
  ~LeafScope() { leaf::context = prev; }
};
}  // namespace ff7rt::addon
