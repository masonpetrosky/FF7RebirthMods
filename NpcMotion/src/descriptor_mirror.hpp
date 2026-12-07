// Mirrors the contents of the game's descriptor heaps, so the resource view behind a heap slot bound at a draw can be
// read on the CPU (the bone buffers). The layouts that say which slot a register is in are common/layouts.hpp's.
// Adapted from ReShade's examples/utils/descriptor_tracking (Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT) by
// way of the Elden Ring DLSS add-on.
// SPDX-License-Identifier: MIT

#pragma once

#include <reshade.hpp>

#include <concurrent_unordered_map.h>
#include <concurrent_vector.h>

#include <cstdint>

namespace npcmotion {

class __declspec(uuid("4c1e8a37-5f0b-4d2e-9a6c-7b3d2e8f1a54")) DescriptorMirror {
 public:
  // Registers the add-on events the mirror needs. Call once as the add-on loads, after register_addon.
  static void RegisterEvents();
  static void UnregisterEvents();

  // The resource view last written to a heap slot (by the game's view creation, descriptor copies or updates).
  reshade::api::resource_view View(reshade::api::descriptor_heap heap, uint32_t offset) const;

 private:
  struct Descriptor {
    reshade::api::descriptor_type type = reshade::api::descriptor_type::sampler;
    reshade::api::resource_view view = {0};
  };
  struct HeapData {
    concurrency::concurrent_vector<Descriptor> descriptors;
  };
  struct HandleHash {
    size_t operator()(uint64_t handle) const { return std::hash<uint64_t>()(handle); }
  };

  static void OnInitDevice(reshade::api::device* device);
  static void OnDestroyDevice(reshade::api::device* device);
  static bool OnCopyDescriptorTables(reshade::api::device* device, uint32_t count,
                                     const reshade::api::descriptor_table_copy* copies);
  static bool OnUpdateDescriptorTables(reshade::api::device* device, uint32_t count,
                                       const reshade::api::descriptor_table_update* updates);

  concurrency::concurrent_unordered_map<uint64_t, HeapData, HandleHash> heaps_;
};

}  // namespace npcmotion
