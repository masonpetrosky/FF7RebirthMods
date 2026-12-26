// SPDX-License-Identifier: MIT

#include "descriptor_mirror.hpp"

#include <d3d12.h>

using namespace reshade::api;

namespace npcmotion {
namespace {

bool IsShaderResource(descriptor_type type) {
  return type == descriptor_type::shader_resource_view || type == descriptor_type::buffer_shader_resource_view;
}

// What ReShade says of a descriptor's handle. (A heap's handle is its ID3D12DescriptorHeap: reshade_api_pipeline.hpp.)
struct Ask {
  device* of;
  HeapTable::Descriptor operator()(uint64_t descriptor) const {
    descriptor_heap heap = {0};
    uint32_t at = 0;
    of->get_descriptor_heap_offset({descriptor}, 0, 0, &heap, &at);
    if (heap.handle == 0) return {};
    const D3D12_DESCRIPTOR_HEAP_DESC desc = reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle)->GetDesc();
    return {heap.handle,
            at,
            desc.NumDescriptors,
            reinterpret_cast<ID3D12Device*>(of->get_native())->GetDescriptorHandleIncrementSize(desc.Type),
            desc.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            (desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0};
  }
};

// The handle of a table's descriptor. (The game's own copies and views come with their descriptor's own.)
uint64_t HandleOf(const Ask& ask, descriptor_table table, uint32_t binding, uint32_t array_offset) {
  const uint64_t farther = uint64_t{binding} + array_offset;
  return farther == 0 ? table.handle : table.handle + farther * ask(table.handle).step;
}

static_assert(sizeof(resource_view) == sizeof(uint64_t));

}  // namespace

void DescriptorMirror::RegisterEvents() {
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::copy_descriptor_tables>(OnCopyDescriptorTables);
  reshade::register_event<reshade::addon_event::update_descriptor_tables>(OnUpdateDescriptorTables);
}

void DescriptorMirror::UnregisterEvents() {
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::copy_descriptor_tables>(OnCopyDescriptorTables);
  reshade::unregister_event<reshade::addon_event::update_descriptor_tables>(OnUpdateDescriptorTables);
}

resource_view DescriptorMirror::View(descriptor_heap heap, uint32_t offset) const {
  return {heaps_.View(heap.handle, offset)};
}

void DescriptorMirror::OnInitDevice(device* device) {
  if (device->get_api() == device_api::d3d12) ff7r::OwnData<DescriptorMirror>::Create(device);
}

void DescriptorMirror::OnDestroyDevice(device* device) {
  ff7r::OwnData<DescriptorMirror>::Destroy(device);
}

bool DescriptorMirror::OnCopyDescriptorTables(device* device, uint32_t count, const descriptor_table_copy* copies) {
  DescriptorMirror* const self = Of(device);
  if (self == nullptr) return false;
  const Ask ask{device};
  HeapTable::Copies followed(self->heaps_);
  for (uint32_t i = 0; i < count; ++i) {
    const descriptor_table_copy& copy = copies[i];
    followed.Add(HandleOf(ask, copy.source_table, copy.source_binding, copy.source_array_offset),
                 HandleOf(ask, copy.dest_table, copy.dest_binding, copy.dest_array_offset), copy.count, ask);
  }
  return false;
}

bool DescriptorMirror::OnUpdateDescriptorTables(device* device, uint32_t count,
                                                const descriptor_table_update* updates) {
  DescriptorMirror* const self = Of(device);
  if (self == nullptr) return false;
  const Ask ask{device};
  for (uint32_t i = 0; i < count; ++i) {
    const descriptor_table_update& update = updates[i];
    self->heaps_.Write(HandleOf(ask, update.table, update.binding, update.array_offset),
                       IsShaderResource(update.type) ? static_cast<const uint64_t*>(update.descriptors) : nullptr,
                       update.count, ask);
  }
  return false;
}

}  // namespace npcmotion
