// SPDX-License-Identifier: MIT

#include "descriptor_mirror.hpp"

using namespace reshade::api;

namespace npcmotion {
namespace {

bool IsShaderResource(descriptor_type type) {
  return type == descriptor_type::shader_resource_view || type == descriptor_type::buffer_shader_resource_view;
}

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
  const auto it = heaps_.find(heap.handle);
  if (it == heaps_.end() || offset >= it->second.descriptors.size()) return {0};
  const Descriptor& d = it->second.descriptors[offset];
  return IsShaderResource(d.type) ? d.view : resource_view{0};
}

void DescriptorMirror::OnInitDevice(device* device) { device->create_private_data<DescriptorMirror>(); }

void DescriptorMirror::OnDestroyDevice(device* device) { device->destroy_private_data<DescriptorMirror>(); }

bool DescriptorMirror::OnCopyDescriptorTables(device* device, uint32_t count, const descriptor_table_copy* copies) {
  auto* self = device->get_private_data<DescriptorMirror>();
  if (self == nullptr) return false;
  for (uint32_t i = 0; i < count; ++i) {
    const descriptor_table_copy& copy = copies[i];
    descriptor_heap src_heap, dst_heap;
    uint32_t src_offset = 0, dst_offset = 0;
    device->get_descriptor_heap_offset(copy.source_table, copy.source_binding, copy.source_array_offset, &src_heap,
                                       &src_offset);
    device->get_descriptor_heap_offset(copy.dest_table, copy.dest_binding, copy.dest_array_offset, &dst_heap,
                                       &dst_offset);
    HeapData& src = self->heaps_[src_heap.handle];
    HeapData& dst = self->heaps_[dst_heap.handle];
    if (src_offset + copy.count > src.descriptors.size()) src.descriptors.grow_to_at_least(src_offset + copy.count);
    if (dst_offset + copy.count > dst.descriptors.size()) dst.descriptors.grow_to_at_least(dst_offset + copy.count);
    for (uint32_t k = 0; k < copy.count; ++k) dst.descriptors[dst_offset + k] = src.descriptors[src_offset + k];
  }
  return false;
}

bool DescriptorMirror::OnUpdateDescriptorTables(device* device, uint32_t count,
                                                const descriptor_table_update* updates) {
  auto* self = device->get_private_data<DescriptorMirror>();
  if (self == nullptr) return false;
  for (uint32_t i = 0; i < count; ++i) {
    const descriptor_table_update& update = updates[i];
    descriptor_heap heap;
    uint32_t offset = 0;
    device->get_descriptor_heap_offset(update.table, update.binding, update.array_offset, &heap, &offset);
    HeapData& data = self->heaps_[heap.handle];
    if (offset + update.count > data.descriptors.size()) data.descriptors.grow_to_at_least(offset + update.count);
    for (uint32_t k = 0; k < update.count; ++k) {
      Descriptor& d = data.descriptors[offset + k];
      d.type = update.type;
      d.view = IsShaderResource(update.type) ? static_cast<const resource_view*>(update.descriptors)[k]
                                             : resource_view{0};
    }
  }
  return false;
}

}  // namespace npcmotion
