// Each command list's bindings as the game sets them (addon_state.hpp). Direct3D 12 has one pipeline slot but separate
// graphics and compute root arguments, followed here per root parameter, so that the compute ones can be put back after
// our work at a culling-chain dispatch and the graphics ones after our sun pass; also the render targets, vertex and
// index buffers, render passes and barriers, and the descriptor heap a table lives in.
// SPDX-License-Identifier: MIT

#include "addon_state.hpp"
#include "gpu_crash.hpp"

namespace ff7rt::addon {

// ReShade API 21 takes GPU addresses for the instance array and the destination acceleration
// structure view. Scratch remains a resource plus offset. Match accel::TlasInputs in replay.
static void BuildSceneTlas(void* context, D3D12_GPU_VIRTUAL_ADDRESS instances, uint32_t count, ID3D12Resource* scratch,
                           D3D12_GPU_VIRTUAL_ADDRESS dest) {
  const acceleration_structure_build_input input{instances, count, false};
  auto* list = static_cast<command_list*>(context);
  list->build_acceleration_structure(acceleration_structure_type::top_level,
                                     acceleration_structure_build_flags::prefer_fast_trace, 1, &input,
                                     resource{reinterpret_cast<uint64_t>(scratch)}, 0, resource_view{},
                                     resource_view{dest}, acceleration_structure_build_mode::build);
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true))
    g_part.Log(reshade::log::level::info, "Recorded the first scene TLAS through ReShade API 21.");
}

void OnInitCommandList(command_list* cmd_list) {
  CommandListData* data = ff7r::OwnData<CommandListData>::Create(cmd_list);
  auto* native = reinterpret_cast<ID3D12CommandList*>(cmd_list->get_native());
  const D3D12_COMMAND_LIST_TYPE type = native->GetType();
  data->usable = type == D3D12_COMMAND_LIST_TYPE_DIRECT || type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
  if (data->usable && cmd_list->get_device()->check_capability(device_caps::ray_tracing))
    data->work.scene_builder = {cmd_list, &BuildSceneTlas};
  data->live = g_ours_live.load(std::memory_order_acquire);  // a list is created open, with no reset
  if (data->live) {
    auto* list = static_cast<ID3D12GraphicsCommandList*>(native);
    gpu_crash::TheCrumbs(list).Begin(list);
  }
  if (type == D3D12_COMMAND_LIST_TYPE_DIRECT) HookExecuteIndirect(static_cast<ID3D12GraphicsCommandList*>(native));
}

void OnDestroyCommandList(command_list* cmd_list) {
  t_water_indirect.Cancel(cmd_list);
  if (auto* data = DataOf(cmd_list); data != nullptr && data->live) g_manager.AtReset(&data->work);
  ff7r::OwnData<CommandListData>::Destroy(cmd_list);
}

void OnResetCommandList(command_list* cmd_list) {
  t_water_indirect.Cancel(cmd_list);
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  data->transfers = {};
  const bool followed = data->live;
  if (followed) g_manager.AtReset(&data->work);  // (the capture's state, which lives with ours)
  data->live = g_ours_live.load(std::memory_order_acquire);
  if (!followed && !data->live) return;  // the lighting is off: nothing to forget
  if (data->live) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    gpu_crash::TheCrumbs(list).Begin(list);
  }
  data->current = {};
  data->current_known = false;
  data->current_pipeline = 0;
  data->heap_cache_count = 0;
  data->upload_cache_count = 0;
  for (auto& e : data->draw_bind_cache) e.pipeline = 0;
  data->draw_bind_next = 0;
  data->lamp_bind_pipeline = 0;
  data->lamp_bind_layout = 0;
  data->lamp_bind_param = 0xFFFFFFFFu;
  data->graphics.Reset();
  data->compute.Reset();
  data->dsv = 0;
  data->render_targets = 0;
  data->rtv_count = 0;
  data->in_render_pass = false;
  data->topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  data->attenuation = nullptr;
  data->attenuation_state = D3D12_RESOURCE_STATE_COMMON;
  data->local_attenuation_pending = false;
  data->sun_drawn_in_list = false;
  data->sun_noted_in_list = false;
  data->list_sun = {};
  data->ao = nullptr;
  data->ao_state = D3D12_RESOURCE_STATE_COMMON;
  data->ao_pending = false;
  data->ao_chain_skipped = false;
  data->shadow_dsv = 0;
  data->shadow_dsv_kind = 0;
  data->ssr_texture = nullptr;
  data->ssr_state = D3D12_RESOURCE_STATE_COMMON;
  data->ssr_depth = data->ssr_gbuffer_a = data->ssr_gbuffer_b = data->ssr_velocity = {};
  data->reflections_in = {};
  data->reflections_pending = false;
  data->reflections_skip_rays = false;
  data->direct_skipped_lights = data->direct_view_asked = data->direct_judge_asked = data->direct_judged = false;
  data->direct_pending = false;
  data->direct_sized = false;
  data->material_pending = false;
  data->votes_pending = false;
  data->direct_has_sun = false;
  data->direct_remap = 0;
  data->direct_prev_lamps = 0;
  data->direct_frame = 0;
  data->direct_cut = false;
  data->drawn_lamps.clear();
  data->viewport_count = data->scissor_count = 0;
  data->view_address = data->view_key = 0;
  data->view_frame = 0xFFFFFFFFu;
  data->view_clip_valid = false;
  data->fit_view_key = 0;  // a new recording judges its views' fit again
  data->fit_frame = 0xFFFFFFFFu;
  data->marks_view_key = 0;
  data->marks_frame = 0xFFFFFFFFu;
  data->colour = {};
  data->colour_view_key = 0;
  data->colour_frame = 0xFFFFFFFFu;
  for (CommandListData::VertexBuffer& vb : data->vertex_buffers) vb = {};
  data->index_buffer = {};
}

void OnBindRenderTargetsAndDepthStencil(command_list* cmd_list, uint32_t count, const resource_view* rtvs,
                                        resource_view dsv) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return;
  data->dsv = dsv.handle;
  data->render_targets = 0;
  for (uint32_t i = 0; i < count && rtvs != nullptr; ++i) data->render_targets += rtvs[i].handle != 0;
  data->rtv_count = rtvs != nullptr ? std::min<uint32_t>(count, 8) : 0;
  for (uint32_t i = 0; i < data->rtv_count; ++i) data->rtvs[i] = rtvs[i].handle;
}

void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return;
  for (uint32_t i = 0; i < count; ++i)
    if (states[i] == dynamic_state::primitive_topology)
      data->topology = static_cast<D3D12_PRIMITIVE_TOPOLOGY>(values[i]);
}

// Direct3D 12 sets all of a list's viewports (or scissors) at once, from 0.
void OnBindViewports(command_list* cmd_list, uint32_t first, uint32_t count, const viewport* viewports) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live || viewports == nullptr) return;
  data->viewport_count = std::min<uint32_t>(first + count, 16);
  for (uint32_t i = first; i < data->viewport_count; ++i) {
    const viewport& v = viewports[i - first];
    data->viewports[i] = {v.x, v.y, v.width, v.height, v.min_depth, v.max_depth};
  }
}

void OnBindScissorRects(command_list* cmd_list, uint32_t first, uint32_t count, const rect* rects) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live || rects == nullptr) return;
  data->scissor_count = std::min<uint32_t>(first + count, 16);
  for (uint32_t i = first; i < data->scissor_count; ++i) {
    const rect& r = rects[i - first];
    data->scissors[i] = {r.left, r.top, r.right, r.bottom};
  }
}

void OnBindVertexBuffers(command_list* cmd_list, uint32_t first, uint32_t count, const resource* buffers,
                         const uint64_t* offsets, const uint32_t* strides) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live || buffers == nullptr) return;
  for (uint32_t i = 0; i < count && first + i < 16; ++i) {
    CommandListData::VertexBuffer& dst = data->vertex_buffers[first + i];
    const uint64_t handle = buffers[i].handle;
    if (dst.buffer != handle) {
      dst.buffer = handle;
      dst.resolved = false;
    }
    dst.offset = offsets != nullptr ? offsets[i] : 0;
    dst.stride = strides != nullptr ? strides[i] : 0;
  }
}

void OnBindIndexBuffer(command_list* cmd_list, resource buffer, uint64_t offset, uint32_t index_size) {
  if (!OursLive()) return;
  if (auto* data = DataOf(cmd_list); data != nullptr && data->live) {
    CommandListData::VertexBuffer& dst = data->index_buffer;
    if (dst.buffer != buffer.handle) {
      dst.buffer = buffer.handle;
      dst.resolved = false;
    }
    dst.offset = offset;
    dst.stride = index_size;
  }
}

// The same through a Direct3D 12 render pass.
bool OnBeginRenderPass(command_list* cmd_list, uint32_t count, const render_pass_render_target_desc* rts,
                       const render_pass_depth_stencil_desc* ds, render_pass_flags) {
  if (!OursLive()) return false;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return false;
  data->dsv = ds != nullptr ? ds->view.handle : 0;
  data->render_targets = 0;
  for (uint32_t i = 0; i < count && rts != nullptr; ++i) data->render_targets += rts[i].view.handle != 0;
  data->rtv_count = 0;
  data->in_render_pass = true;  // our sun pass cannot set render targets inside one
  return false;
}

bool OnEndRenderPass(command_list* cmd_list) {
  if (!OursLive()) return false;
  if (auto* data = DataOf(cmd_list)) data->in_render_pass = false;
  return false;
}

namespace {

// A barrier on the scene depth after the base pass dispatch we took it from: its state is no longer the one the check
// relies on (the depth plane in DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE).
// ReShade's resource usage values are Direct3D 12's states (general: COMMON).
D3D12_RESOURCE_STATES StatesOf(resource_usage usage) {
  const uint32_t v = static_cast<uint32_t>(usage);
  return (v & 0x80000000u) != 0 ? D3D12_RESOURCE_STATE_COMMON : static_cast<D3D12_RESOURCE_STATES>(v);
}

}  // namespace

// Also: the light attenuation texture's, the AO texture's and the SSR texture's states after the game's barriers on
// them.
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage* old_states,
               const resource_usage* new_states) {
  const bool live = OursLive();
  if (!live && !g_trace_transfers) return;
  auto* data = DataOf(cmd_list);
  if (!data) return;
  if (g_trace_transfers) {
    for (uint32_t i = 0; i < count; ++i)
      g_mesh_registry.Barrier(data->transfers, resources[i].handle,
                              old_states ? static_cast<uint32_t>(old_states[i]) : UINT32_MAX,
                              new_states ? static_cast<uint32_t>(new_states[i]) : UINT32_MAX);
  }
  if (!live || !data->live) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto* r = reinterpret_cast<ID3D12Resource*>(resources[i].handle);
    if (r == nullptr) continue;
    if (data->work.depth.depth != nullptr && r == data->work.depth.depth) data->work.depth_touched = true;
    if (r == data->attenuation && new_states != nullptr) data->attenuation_state = StatesOf(new_states[i]);
    if (r == data->ao && new_states != nullptr) data->ao_state = StatesOf(new_states[i]);
    if (r == data->ssr_texture && new_states != nullptr) data->ssr_state = StatesOf(new_states[i]);
  }
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline) {
  if (!OursLive()) {  // before ours start: only the world's frames counted (FollowRayReconstruction)
    if (IsSampleGiPipeline(pipeline.handle)) ++g_sample_gi_dispatches;
    return;
  }
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  // The worker can finish both water clones between two binds of the very same pipeline.
  if (pipeline.handle == data->current_pipeline && data->current.clone == 0 && !data->current.water_pending) return;
  data->current_pipeline = pipeline.handle;
  const uint64_t gen = g_pipelines_generation.load(std::memory_order_acquire);
  if (data->pipeline_cache_gen != gen) {
    for (auto& e : data->pipeline_cache) e.handle = 0;
    data->pipeline_cache_gen = gen;
  }
  const size_t slot = ((pipeline.handle >> 6) ^ (pipeline.handle >> 13)) & CommandListData::kPipelineCacheMask;
  CommandListData::PipelineCacheEntry& entry = data->pipeline_cache[slot];
  if (entry.handle != pipeline.handle || pipeline.handle == 0) {
    std::shared_lock lock(g_pipelines_mutex);
    const auto it = g_pipelines.find(pipeline.handle);
    entry.handle = pipeline.handle;
    if (it != g_pipelines.end()) {
      entry.known = true;
      entry.info = it->second;
    } else {
      entry.known = false;
    }
  }
  if (entry.known) {
    data->current = entry.info;
    if (entry.info.water_pending) ++g_water_early_binds;
    data->current_known = true;
  } else if (data->current_known) {
    data->current = {};
    data->current_known = false;
  }
  // While our ambient light is on, bind the composite clone matching ActiveAmbientEngine(): kOurs for PathIndirect and
  // HybridRr (occlusion already in B), or kProbes for DDGI probes alone.
  if (data->current.clone != 0 && data->usable && data->live && NeedsProbes()) {
    const uint64_t clone =
        data->current.clone_ours != 0 && CompositeUsesOursClone() ? data->current.clone_ours : data->current.clone;
    cmd_list->bind_pipeline(stages, reshade::api::pipeline{clone});
    data->current_pipeline = clone;
    ++g_clone_binds;
  }
}

namespace {

Bound& BoundFor(CommandListData& data, shader_stage stages) {
  return (stages & shader_stage::compute) != 0 ? data.compute : data.graphics;
}

}  // namespace

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return;
  Bound& bound = BoundFor(*data, stages);
  bound.Use(layout);
  if (bound.tables.size() < first + count) bound.tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) bound.tables[first + i] = tables[i];
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live || update.count == 0 || update.descriptors == nullptr) return;
  Bound& bound = BoundFor(*data, stages);
  bound.Use(layout);
  if (bound.buffers.size() <= param) bound.buffers.resize(param + 1);
  switch (update.type) {
    case descriptor_type::constant_buffer:
    case descriptor_type::buffer_shader_resource_view:
    case descriptor_type::buffer_unordered_access_view:
      bound.buffers[param] = {update.type, static_cast<const buffer_range*>(update.descriptors)[0]};
      break;
    default:
      bound.buffers[param] = {};  // not a root buffer we can put back
      bound.buffers[param].opaque = true;
      break;
  }
}

void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values) {
  if (!OursLive()) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || !data->live) return;
  Bound& bound = BoundFor(*data, stages);
  bound.Use(layout);
  if (bound.constants.size() <= param) bound.constants.resize(param + 1);
  std::vector<uint32_t>& c = bound.constants[param];
  if (c.size() < first + count) c.resize(first + count);
  memcpy(c.data() + first, values, count * sizeof(uint32_t));
}

D3D12_GPU_VIRTUAL_ADDRESS Address(const buffer_range& range) {
  if (range.buffer.handle == 0) return 0;
  return reinterpret_cast<ID3D12Resource*>(range.buffer.handle)->GetGPUVirtualAddress() + range.offset;
}

namespace {

bool IsTable(pipeline_layout_param_type type) {
  return type == pipeline_layout_param_type::descriptor_table ||
         type == pipeline_layout_param_type::descriptor_table_with_flags;
}

}  // namespace

// Whether the compute root arguments set in this command list can be put back after our pass. A table or root
// constants the game never set are undefined before our pass and stay undefined after it (the game sets them before a
// shader of its own reads them), so they need nothing. A root buffer that was not seen may have been set after all
// (ReShade reports one only when it can resolve its address), so an unseen root buffer blocks.
bool CanRestore(const ff7r::Layouts& layouts, const Bound& bound, std::string* why, const char* stage) {
  if (bound.layout == 0) {
    *why = std::string("no ") + stage + " layout";
    return false;
  }
  const std::vector<pipeline_layout_param_type> types = layouts.ParamTypes(bound.layout);
  if (types.empty()) {
    *why = std::string("unknown ") + stage + " layout";
    return false;
  }
  for (size_t i = 0; i < types.size(); ++i) {
    if (!IsTable(types[i]) && layouts.IsSamplerParam(bound.layout, i)) continue;  // static samplers
    if (IsTable(types[i]) || types[i] == pipeline_layout_param_type::push_constants) continue;
    if (i >= bound.buffers.size() || bound.buffers[i].type == descriptor_type::sampler ||
        bound.buffers[i].range.buffer.handle == 0) {
      *why = std::string(stage) + " root buffer " + std::to_string(i) + " not seen (" + layouts.Describe(bound.layout) +
             ")";
      return false;
    }
  }
  return true;
}

// Whether RestoreCompute puts back everything the game has set for the compute dispatch it is about to run: its layout
// and every root buffer it gave since. One it never set under this layout its dispatch does not read, so unlike
// CanRestore (the chains', whose layouts we know) this asks for no parameter the game left alone: it must hold before
// any compute dispatch of the game's, whatever its pipeline.
bool CanRestoreSet(const Bound& bound, std::string* why) {
  if (bound.layout == 0) {
    *why = "no compute layout";
    return false;
  }
  for (size_t i = 0; i < bound.buffers.size(); ++i) {
    const RootBuffer& b = bound.buffers[i];
    if (b.opaque || (b.type != descriptor_type::sampler && b.range.buffer.handle == 0)) {
      *why = "compute root parameter " + std::to_string(i) + " set to what we cannot put back";
      return false;
    }
  }
  return true;
}

void RestoreCompute(ID3D12GraphicsCommandList* list, const Bound& bound) {
  list->SetComputeRootSignature(reinterpret_cast<ID3D12RootSignature*>(bound.layout.handle));
  for (UINT i = 0; i < bound.tables.size(); ++i)
    if (bound.tables[i] != 0)
      list->SetComputeRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{bound.tables[i].handle});
  for (UINT i = 0; i < bound.buffers.size(); ++i) {
    const RootBuffer& b = bound.buffers[i];
    const D3D12_GPU_VIRTUAL_ADDRESS address = Address(b.range);
    if (address == 0) continue;
    if (b.type == descriptor_type::constant_buffer) list->SetComputeRootConstantBufferView(i, address);
    if (b.type == descriptor_type::buffer_shader_resource_view) list->SetComputeRootShaderResourceView(i, address);
    if (b.type == descriptor_type::buffer_unordered_access_view) list->SetComputeRootUnorderedAccessView(i, address);
  }
  for (UINT i = 0; i < bound.constants.size(); ++i)
    if (!bound.constants[i].empty())
      list->SetComputeRoot32BitConstants(i, static_cast<UINT>(bound.constants[i].size()), bound.constants[i].data(), 0);
}

void RestoreGraphics(ID3D12GraphicsCommandList* list, const Bound& bound, ID3D12RootSignature* override_root) {
  list->SetGraphicsRootSignature(
      override_root != nullptr ? override_root : reinterpret_cast<ID3D12RootSignature*>(bound.layout.handle));
  for (UINT i = 0; i < bound.tables.size(); ++i)
    if (bound.tables[i] != 0)
      list->SetGraphicsRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{bound.tables[i].handle});
  for (UINT i = 0; i < bound.buffers.size(); ++i) {
    const RootBuffer& b = bound.buffers[i];
    const D3D12_GPU_VIRTUAL_ADDRESS address = Address(b.range);
    if (address == 0) continue;
    if (b.type == descriptor_type::constant_buffer) list->SetGraphicsRootConstantBufferView(i, address);
    if (b.type == descriptor_type::buffer_shader_resource_view) list->SetGraphicsRootShaderResourceView(i, address);
    if (b.type == descriptor_type::buffer_unordered_access_view) list->SetGraphicsRootUnorderedAccessView(i, address);
  }
  for (UINT i = 0; i < bound.constants.size(); ++i)
    if (!bound.constants[i].empty())
      list->SetGraphicsRoot32BitConstants(i, static_cast<UINT>(bound.constants[i].size()), bound.constants[i].data(),
                                          0);
}

ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle) {
  descriptor_heap heap = {0};
  dev->get_descriptor_heap_offset(descriptor_table{gpu_handle}, 0, 0, &heap, nullptr);
  return reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle);
}

ID3D12DescriptorHeap* HeapOfCached(device* dev, CommandListData& data, uint64_t gpu_handle) {
  if (gpu_handle == 0) return nullptr;
  for (uint32_t i = 0; i < data.heap_cache_count; ++i) {
    const CommandListData::HeapRange& r = data.heap_cache[i];
    if (gpu_handle >= r.start && gpu_handle < r.end) return r.heap;
  }
  ID3D12DescriptorHeap* h = HeapOf(dev, gpu_handle);
  if (h != nullptr && g_srv_increment != 0) {
    const uint64_t start = h->GetGPUDescriptorHandleForHeapStart().ptr;
    const uint64_t end = start + uint64_t{h->GetDesc().NumDescriptors} * g_srv_increment;
    if (gpu_handle >= start && gpu_handle < end) {
      const uint32_t idx = data.heap_cache_count < 4 ? data.heap_cache_count++ : 3;
      data.heap_cache[idx] = {h, start, end};
    }
  }
  return h;
}

// The game's descriptors of this dispatch for each resource the kind reads, its constant buffers, and the heap the
// tables live in (all in one).
bool MakeBindings(device* dev, const ff7r::Layouts& layouts, const Bound& bound, ff7rt::PassKind kind,
                  shader_stage stage, ff7rt::survey::GameBindings* game, ID3D12DescriptorHeap** heap, std::string* why,
                  uint32_t groups_register) {
  size_t count = 0;
  const ff7rt::PassResource* resources = ff7rt::PassResources(kind, &count);
  game->kind = kind;
  *heap = nullptr;
  for (size_t i = 0; i < count; ++i) {
    ff7r::Layouts::Slot slot;
    if (!layouts.LocateShaderResource(bound.layout, bound.tables, resources[i].pixel ? shader_stage::pixel : stage,
                                      resources[i].reg, resources[i].space, &slot)) {
      // An optional one (the shadow mesh passes' texture coordinates): the previous table stands in, never read.
      if (resources[i].optional && i > 0) {
        game->tables[i] = game->tables[i - 1];
        game->uv_sets = 0;
        continue;
      }
      *why = std::string(resources[i].name) + " is in no bound table (" + layouts.Describe(bound.layout) + ")";
      return false;
    }
    game->tables[i].ptr = bound.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
    ID3D12DescriptorHeap* h = HeapOf(dev, game->tables[i].ptr);
    if (h == nullptr || (*heap != nullptr && h != *heap)) {
      *why = "the tables are not all in one descriptor heap";
      return false;
    }
    *heap = h;
  }
  const auto root_cbv = [&](shader_stage at, uint32_t reg, D3D12_GPU_VIRTUAL_ADDRESS* address) {
    uint32_t param = 0;
    if (!layouts.LocateRootConstantBuffer(bound.layout, at, reg, 0, &param) || param >= bound.buffers.size() ||
        bound.buffers[param].type != descriptor_type::constant_buffer)
      return false;
    *address = Address(bound.buffers[param].range);
    return *address != 0;
  };
  if (!root_cbv(stage, 0, &game->globals)) {
    *why = "no $Globals at b0";
    return false;
  }
  const bool batched = kind == ff7rt::PassKind::kBase || kind == ff7rt::PassKind::kMasked ||
                       kind == ff7rt::PassKind::kAlbedo || kind == ff7rt::PassKind::kShadowMesh ||
                       kind == ff7rt::PassKind::kCulling;
  if (batched && !root_cbv(stage, groups_register, &game->groups)) {
    *why = "no groups at b" + std::to_string(groups_register);
    return false;
  }
  if ((kind == ff7rt::PassKind::kMasked || kind == ff7rt::PassKind::kAlbedo) &&
      !root_cbv(shader_stage::pixel, 0, &game->pixel_globals)) {
    *why = "no pixel shader $Globals at b0";
    return false;
  }
  return true;
}

}  // namespace ff7rt::addon
