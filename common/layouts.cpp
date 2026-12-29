// SPDX-License-Identifier: MIT

#include "common/layouts.hpp"

#include <cstring>

// The add-on file this code is linked into (the linker's name for its image base).
extern "C" IMAGE_DOS_HEADER __ImageBase;

using namespace reshade::api;

namespace ff7r {
namespace {

// The device's private data key of this add-on file's tracking: a fixed half and the file's image base. One uuid
// for the class would be the same in every add-on built with it, and two of them side by side would take each other's.
struct Key {
  uint8_t bytes[16];
  Key() {
    constexpr uint64_t kTag = 0x7374756f79614c52;  // "RLayouts"
    const uint64_t file = reinterpret_cast<uint64_t>(&__ImageBase);
    std::memcpy(bytes, &kTag, 8);
    std::memcpy(bytes + 8, &file, 8);
  }
};

const Key kKey;

// The parts registered (Load and Unload run one at a time, under the loader lock).
int g_users = 0;

bool IsShaderResource(descriptor_type type) {
  return type == descriptor_type::shader_resource_view || type == descriptor_type::buffer_shader_resource_view;
}

bool IsUnorderedAccess(descriptor_type type) {
  return type == descriptor_type::unordered_access_view || type == descriptor_type::buffer_unordered_access_view;
}

bool IsTable(pipeline_layout_param_type type) {
  return type == pipeline_layout_param_type::descriptor_table ||
         type == pipeline_layout_param_type::descriptor_table_with_flags;
}

// Root descriptors. ReShade reports those of a version 1.1 root signature (which carry flags, as the game's do) as
// push_descriptors_with_ranges_and_flags, with one range.
bool IsPush(pipeline_layout_param_type type) {
  return type == pipeline_layout_param_type::push_descriptors ||
         type == pipeline_layout_param_type::push_descriptors_with_ranges ||
         type == pipeline_layout_param_type::push_descriptors_with_ranges_and_flags;
}

const char* TypeName(descriptor_type type) {
  switch (type) {
    case descriptor_type::sampler:
      return "sampler";
    case descriptor_type::sampler_with_resource_view:
      return "sampler+srv";
    case descriptor_type::shader_resource_view:
      return "srv";
    case descriptor_type::unordered_access_view:
      return "uav";
    case descriptor_type::buffer_shader_resource_view:
      return "buffer-srv";
    case descriptor_type::buffer_unordered_access_view:
      return "buffer-uav";
    case descriptor_type::constant_buffer:
      return "cbv";
    default:
      return "other";
  }
}

std::string Stages(shader_stage stages) {
  if (stages == shader_stage::all) return "all";
  std::string out;
  if ((stages & shader_stage::vertex) != 0) out += "vs";
  if ((stages & shader_stage::pixel) != 0) out += out.empty() ? "ps" : "+ps";
  if ((stages & shader_stage::compute) != 0) out += out.empty() ? "cs" : "+cs";
  if ((stages & shader_stage::mesh) != 0) out += out.empty() ? "ms" : "+ms";
  if ((stages & shader_stage::amplification) != 0) out += out.empty() ? "as" : "+as";
  return out.empty() ? "other" : out;
}

}  // namespace

void Layouts::RegisterEvents() {
  if (g_users++ != 0) return;
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::register_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
}

void Layouts::UnregisterEvents() {
  if (g_users == 0 || --g_users != 0) return;
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
}

const Layouts* Layouts::Of(device* device) {
  return Find(device);
}

Layouts* Layouts::Find(device* device) {
  uint64_t data = 0;
  device->get_private_data(kKey.bytes, &data);
  return reinterpret_cast<Layouts*>(data);
}

bool Layouts::Locate(pipeline_layout layout, const std::vector<descriptor_table>& tables, shader_stage stage,
                     uint32_t reg, uint32_t space, bool unordered_access, Slot* slot) const {
  const auto it = layouts_.find(layout.handle);
  if (it == layouts_.end()) return false;
  const std::vector<Param>& params = it->second;
  for (size_t index = 0; index < params.size() && index < tables.size(); ++index) {
    if (tables[index] == 0 || !IsTable(params[index].type)) continue;
    for (const descriptor_range& range : params[index].ranges) {
      const bool kind = unordered_access ? IsUnorderedAccess(range.type) : IsShaderResource(range.type);
      if ((range.visibility & stage) == 0 || !kind || range.dx_register_space != space) continue;
      if (reg < range.dx_register_index || (range.count != UINT32_MAX && reg - range.dx_register_index >= range.count))
        continue;
      slot->param = static_cast<uint32_t>(index);
      slot->binding = range.binding + (reg - range.dx_register_index);
      return true;
    }
  }
  return false;
}

bool Layouts::LocateRootConstantBuffer(pipeline_layout layout, shader_stage stage, uint32_t reg, uint32_t space,
                                       uint32_t* param) const {
  const auto it = layouts_.find(layout.handle);
  if (it == layouts_.end()) return false;
  for (size_t index = 0; index < it->second.size(); ++index) {
    const Param& p = it->second[index];
    if (!IsPush(p.type) || p.ranges.size() != 1) continue;
    const descriptor_range& r = p.ranges[0];
    if (r.type == descriptor_type::constant_buffer && (r.visibility & stage) != 0 && r.dx_register_index == reg &&
        r.dx_register_space == space) {
      *param = static_cast<uint32_t>(index);
      return true;
    }
  }
  return false;
}

std::string Layouts::Describe(pipeline_layout layout) const {
  const auto it = layouts_.find(layout.handle);
  if (it == layouts_.end()) return "unknown layout";
  std::string out = std::to_string(it->second.size()) + " parameters:";
  for (size_t index = 0; index < it->second.size(); ++index) {
    const Param& p = it->second[index];
    std::string kind = "type" + std::to_string(static_cast<int>(p.type));
    if (IsTable(p.type)) kind = "table";
    if (IsPush(p.type)) kind = "push";
    if (p.type == pipeline_layout_param_type::push_constants) kind = "constants";
    out += " " + std::to_string(index) + ":" + kind + "(";
    for (size_t r = 0; r < p.ranges.size(); ++r) {
      const descriptor_range& range = p.ranges[r];
      out += (r == 0 ? "" : ", ") + std::string(TypeName(range.type)) + " r" + std::to_string(range.dx_register_index) +
             (range.dx_register_space != 0 ? " space" + std::to_string(range.dx_register_space) : "") +
             (range.count != 1 ? " x" + std::to_string(static_cast<int>(range.count)) : "") + " " +
             Stages(range.visibility);
    }
    out += ")";
  }
  return out;
}

std::vector<pipeline_layout_param_type> Layouts::ParamTypes(pipeline_layout layout) const {
  std::vector<pipeline_layout_param_type> types;
  const auto it = layouts_.find(layout.handle);
  if (it == layouts_.end()) return types;
  for (const Param& p : it->second) types.push_back(p.type);
  return types;
}

bool Layouts::IsSamplerParam(pipeline_layout layout, size_t index) const {
  const auto it = layouts_.find(layout.handle);
  if (it == layouts_.end() || index >= it->second.size() || it->second[index].ranges.empty()) return false;
  for (const descriptor_range& range : it->second[index].ranges)
    if (range.type != descriptor_type::sampler) return false;
  return true;
}

void Layouts::OnInitDevice(device* device) {
  device->set_private_data(kKey.bytes, reinterpret_cast<uint64_t>(new Layouts()));
}

void Layouts::OnDestroyDevice(device* device) {
  delete Find(device);
  device->set_private_data(kKey.bytes, 0);
}

void Layouts::OnInitPipelineLayout(device* device, uint32_t count, const pipeline_layout_param* params,
                                   pipeline_layout layout) {
  Layouts* self = Find(device);
  if (self == nullptr) return;
  std::vector<Param> copy(count);
  for (uint32_t i = 0; i < count; ++i) {
    copy[i].type = params[i].type;
    switch (params[i].type) {
      case pipeline_layout_param_type::descriptor_table:
      case pipeline_layout_param_type::push_descriptors_with_ranges:
        copy[i].ranges.assign(params[i].descriptor_table.ranges,
                              params[i].descriptor_table.ranges + params[i].descriptor_table.count);
        break;
      case pipeline_layout_param_type::descriptor_table_with_flags:
      case pipeline_layout_param_type::push_descriptors_with_ranges_and_flags:
        for (uint32_t r = 0; r < params[i].descriptor_table_with_flags.count; ++r)
          copy[i].ranges.push_back(params[i].descriptor_table_with_flags.ranges[r]);  // slices off the flags
        break;
      case pipeline_layout_param_type::push_descriptors:
        copy[i].ranges.push_back(params[i].push_descriptors);
        break;
      default:
        break;
    }
  }
  self->layouts_[layout.handle] = std::move(copy);
}

void Layouts::OnDestroyPipelineLayout(device* device, pipeline_layout layout) {
  Layouts* self = Find(device);
  if (self == nullptr) return;
  const auto it = self->layouts_.find(layout.handle);
  if (it != self->layouts_.end()) it->second.clear();  // concurrent_unordered_map cannot erase safely
}

}  // namespace ff7r
