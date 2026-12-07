// The game's root signatures (pipeline layouts), one copy for all our add-ons (docs/one-addon.md, step 3c): where the
// register a shader reads at a draw or dispatch is bound among the descriptor tables and root descriptors set for it.
// Only the layouts, not the descriptors' contents (NPC Motion mirrors those itself: a mirror cost 1.2-2.5 ms of CPU
// time a frame in this game, RayTracing/docs/recon.md, probe session 1). Adapted from ReShade's
// examples/utils/descriptor_tracking (Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT) by way of the Elden Ring
// DLSS add-on.
// SPDX-License-Identifier: MIT

#pragma once

#include <reshade.hpp>

#include <concurrent_unordered_map.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ff7r {

class Layouts {
 public:
  // A part that looks layouts up registers the tracking's events as it loads (after register_addon) and unregisters
  // them as it unloads. In one add-on file the first part to register does it and the last to unregister undoes it,
  // so the parts share one tracking.
  static void RegisterEvents();
  static void UnregisterEvents();

  // The tracking of `device`'s layouts, or null outside its init_device and destroy_device. One per device for each
  // add-on file: two of our add-ons loaded side by side keep their own.
  static const Layouts* Of(reshade::api::device* device);

  // Where the shader resource view of register t`reg` (space `space`) for `stage` lives, given the layout and the
  // descriptor tables bound per root parameter (index = parameter): the table's parameter and the binding (offset
  // in descriptors from the table's start). False when no bound table covers the register.
  struct Slot {
    uint32_t param = 0;
    uint32_t binding = 0;
  };
  bool LocateShaderResource(reshade::api::pipeline_layout layout,
                            const std::vector<reshade::api::descriptor_table>& tables,
                            reshade::api::shader_stage stage, uint32_t reg, uint32_t space, Slot* slot) const {
    return Locate(layout, tables, stage, reg, space, false, slot);
  }
  // The same for the unordered access view of register u`reg` (Ray Tracing's stage 5 writes SampleGI's B through it).
  bool LocateUnorderedAccess(reshade::api::pipeline_layout layout,
                             const std::vector<reshade::api::descriptor_table>& tables,
                             reshade::api::shader_stage stage, uint32_t reg, uint32_t space, Slot* slot) const {
    return Locate(layout, tables, stage, reg, space, true, slot);
  }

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

 private:
  struct Param {
    reshade::api::pipeline_layout_param_type type = reshade::api::pipeline_layout_param_type::push_descriptors;
    std::vector<reshade::api::descriptor_range> ranges;
  };
  struct HandleHash {
    size_t operator()(uint64_t handle) const { return std::hash<uint64_t>()(handle); }
  };

  static Layouts* Find(reshade::api::device* device);
  bool Locate(reshade::api::pipeline_layout layout, const std::vector<reshade::api::descriptor_table>& tables,
              reshade::api::shader_stage stage, uint32_t reg, uint32_t space, bool unordered_access, Slot* slot) const;

  static void OnInitDevice(reshade::api::device* device);
  static void OnDestroyDevice(reshade::api::device* device);
  static void OnInitPipelineLayout(reshade::api::device* device, uint32_t count,
                                   const reshade::api::pipeline_layout_param* params,
                                   reshade::api::pipeline_layout layout);
  static void OnDestroyPipelineLayout(reshade::api::device* device, reshade::api::pipeline_layout layout);

  concurrency::concurrent_unordered_map<uint64_t, std::vector<Param>, HandleHash> layouts_;
};

}  // namespace ff7r
