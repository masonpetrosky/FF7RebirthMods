// Tracks root signatures (pipeline layouts) and the contents of descriptor heaps, so the resource view bound to a
// shader register at a draw can be looked up and replaced. Adapted from ReShade's examples/utils/descriptor_tracking
// (Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT) by way of the Elden Ring DLSS add-on.
// SPDX-License-Identifier: MIT

#pragma once

#include <reshade.hpp>

#include <concurrent_unordered_map.h>
#include <concurrent_vector.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ff7rt {

class __declspec(uuid("7d2a4e91-3c5b-4f8e-a1d6-9b0c2e7f5a13")) Descriptors {
 public:
  // Registers the add-on events the tracking needs. Call once from DllMain after register_addon. `mirror` also follows
  // every descriptor copy and update so View() works; it costs 1.2-2.5 ms of CPU time a frame in this game, so the
  // ray tracing add-on tracks only the layouts (LocateShaderResource) and leaves the descriptors to the GPU.
  static void RegisterEvents(bool mirror);
  static void UnregisterEvents();

  // Where the shader resource view of register t`reg` (space `space`) for `stage` lives, given the layout and the
  // descriptor tables bound per root parameter (index = parameter): the table's parameter and the binding (offset
  // in descriptors from the table's start). False when no bound table covers the register.
  struct Slot {
    uint32_t param = 0;
    uint32_t binding = 0;
  };
  bool LocateShaderResource(reshade::api::pipeline_layout layout,
                            const std::vector<reshade::api::descriptor_table>& tables,
                            reshade::api::shader_stage stage, uint32_t reg, uint32_t space, Slot* slot) const;

  // The root parameter holding constant buffer b`reg` (space `space`) for `stage` as a root descriptor.
  bool LocateRootConstantBuffer(reshade::api::pipeline_layout layout, reshade::api::shader_stage stage, uint32_t reg,
                                uint32_t space, uint32_t* param) const;

  // The layout's parameters in short form (for the log), e.g. "0:table(srv t0 x64 ps) 9:push(cbv b1 vs)".
  std::string Describe(reshade::api::pipeline_layout layout) const;

  // The type of each root parameter of a layout (empty when the layout is unknown).
  std::vector<reshade::api::pipeline_layout_param_type> ParamTypes(reshade::api::pipeline_layout layout) const;

  // Whether parameter `index` holds only samplers: ReShade lists a Direct3D 12 root signature's static samplers as an
  // extra parameter after the real ones; they are part of the root signature, with nothing to bind or put back.
  bool IsSamplerParam(reshade::api::pipeline_layout layout, size_t index) const;

  // The resource view last written to a heap slot (by the game's view creation, descriptor copies or updates).
  reshade::api::resource_view View(reshade::api::descriptor_heap heap, uint32_t offset) const;

  // What the mirror costs: QueryPerformanceCounter ticks spent in its copy and update handlers, and their calls and
  // descriptors, since the start (the probe reports the difference per logging window).
  struct Cost {
    uint64_t ticks = 0;
    uint64_t calls = 0;
    uint64_t descriptors = 0;
  };
  static Cost cost();

 private:
  struct Param {
    reshade::api::pipeline_layout_param_type type = reshade::api::pipeline_layout_param_type::push_descriptors;
    std::vector<reshade::api::descriptor_range> ranges;
  };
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
  static void OnInitPipelineLayout(reshade::api::device* device, uint32_t count,
                                   const reshade::api::pipeline_layout_param* params,
                                   reshade::api::pipeline_layout layout);
  static void OnDestroyPipelineLayout(reshade::api::device* device, reshade::api::pipeline_layout layout);
  static bool OnCopyDescriptorTables(reshade::api::device* device, uint32_t count,
                                     const reshade::api::descriptor_table_copy* copies);
  static bool OnUpdateDescriptorTables(reshade::api::device* device, uint32_t count,
                                       const reshade::api::descriptor_table_update* updates);

  concurrency::concurrent_unordered_map<uint64_t, HeapData, HandleHash> heaps_;
  concurrency::concurrent_unordered_map<uint64_t, std::vector<Param>, HandleHash> layouts_;
};

}  // namespace ff7rt
