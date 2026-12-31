// ReShade D3D12 push_descriptors payloads for root arguments.
// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>
#include <reshade_api.hpp>

namespace ff7r {
struct RootBuffer {
  using Type = reshade::api::descriptor_type;
  Type type = Type::sampler;  // unset
  reshade::api::buffer_range range{};
  uint64_t address = 0;
  bool opaque = false;

  template <typename Resolve>
  static RootBuffer Decode(const reshade::api::descriptor_table_update& update, Resolve resolve) {
    RootBuffer result;
    if (!update.descriptors || update.count != 1) {
      result.opaque = true;
      return result;
    }
    result.type = update.type;
    switch (update.type) {
      case Type::constant_buffer:
        result.range = *static_cast<const reshade::api::buffer_range*>(update.descriptors);
        if (result.range.buffer.handle) result.address = resolve(result.range);
        break;
      case Type::acceleration_structure:
        result.type = Type::buffer_shader_resource_view;
        [[fallthrough]];
      case Type::buffer_shader_resource_view:
      case Type::buffer_unordered_access_view:
        // BufferLocation is a GPU address, never an ID3D12Resource pointer.
        std::memcpy(&result.address, update.descriptors, sizeof(result.address));
        break;
      default:
        result.opaque = true;
    }
    return result;
  }
};
}  // namespace ff7r
