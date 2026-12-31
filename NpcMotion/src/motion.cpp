// FF7 Rebirth NPC Motion
// ReShade add-on that fixes the motion vectors of characters whose animation the game did not update this frame.
//
// FINAL FANTASY VII REBIRTH (UE 4.26) throttles character animation with the animation budget allocator
// (a.Budget.MaxTickRate=3, no interpolation), so a townsperson's pose is often updated only every second or third
// frame. A skinned mesh keeps two GPU bone buffers, and on frames without an update UE 4.26's GPU skin vertex factory
// still binds the older one as PreviousBoneMatrices with PerBoneMotionBlur on: the velocity the base pass writes
// repeats the last update's motion while the pose stands still. DLSS (and the game's TAA and motion blur) then
// reproject those characters from the wrong place, which shows as blurry edges. UE 4.27 binds the current bones as
// the previous ones in that case; this add-on does the same at the D3D12 level.
//
// The game gives every pose update a new bone buffer, so a draw whose BoneMatrices buffer was some draw's
// BoneMatrices in the previous frame has not been updated: its PreviousBoneMatrices descriptor is overwritten with
// the BoneMatrices one in the draw's own descriptor table. Skinning motion becomes zero for that frame; the
// character's movement through the world (its transform) still produces motion vectors.

// Command tracking, view reads and correction of repeated skinning motion.
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_set>
#include <vector>

#include "command_lists.hpp"
#include "common/layouts.hpp"
#include "common/recent.hpp"
#include "common/root_buffer.hpp"
#include "descriptor_mirror.hpp"
#include "dlss_fg.hpp"
#include "dlss_probe.hpp"
#include "motion_runtime.hpp"
#include "ray_reconstruction.hpp"
#include "skin_shaders.hpp"

using namespace reshade::api;

#ifdef FF7_MARKER_TRIAL
#include "marker_trial.hpp"
#endif
extern "C" unsigned long long FF7NM_CameraCuts();
extern "C" bool FF7NM_InCameraCut();
namespace npcmotion::runtime {
namespace {
BoneHistory bones;
}  // namespace

Stats LastFrame(uint64_t* frames) {
  return bones.LastFrame(frames);
}

namespace {
// Per command list: the bound graphics pipeline (if it skins with previous bones), root signature and tables, plus
// full D3D12 descriptor-heap / root-argument / PSO state so DLSS-FG's 8-bit UIAlpha compute pass can restore Unreal's
// command list bit-for-bit without clobbering subsequent draws (e.g. the final HDR UI composite).
using RootBuffer = ff7r::RootBuffer;
struct BoundStage {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
  std::vector<RootBuffer> buffers;
  std::vector<std::vector<uint32_t>> constants;
  void Clear() {
    layout = {0};
    tables.clear();
    buffers.clear();
    constants.clear();
  }
};
struct CommandListData;
using CommandLists = npcmotion::CommandLists<CommandListData>;
struct __declspec(uuid("9b5d3c21-7e64-4f0a-8c1d-2a6e9f4b7d38")) CommandListData {
  CommandLists::Key key;
  bool skinned = false;
  SkinRegisters registers;
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;  // index = root parameter of `layout`
  std::vector<buffer_range> root_cbvs;   // root constant buffers, index = root parameter of `layout`
  buffer_range view = {};                // the View buffer last read in this list, and its frame's number
  uint32_t view_frame = 0;
  bool gbuffer = false;     // the G-buffer's targets are bound
  uint32_t view_seeks = 0;  // how many draws were asked for the View without naming it (SeekView)
  // Full state for RestoreCmdListState:
  ID3D12GraphicsCommandList* native_list = nullptr;
  ID3D12PipelineState* last_pso = nullptr;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> srv_heap;
  uint64_t srv_start = 0, srv_end = 0;
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> smp_heap;
  uint64_t smp_start = 0, smp_end = 0;
  BoundStage gfx, cmp;
};
CommandListData* DataOf(command_list* cmd_list) {
  return ff7r::OwnData<CommandListData>::Of(cmd_list);
}

CommandLists g_cmd_map;
thread_local CommandLists::Key t_last_cmd;
thread_local bool t_in_uialpha = false;

D3D12_GPU_VIRTUAL_ADDRESS BufferGpuVa(const buffer_range& r) {
  if (r.buffer == 0) return 0;
  auto* res = reinterpret_cast<ID3D12Resource*>(r.buffer.handle);
  return res ? res->GetGPUVirtualAddress() + r.offset : 0;
}

void TrackHeapOfTable(device* dev, CommandListData* data, descriptor_table table) {
  const uint64_t ptr = table.handle;
  if (ptr == 0) return;
  if ((ptr >= data->srv_start && ptr < data->srv_end) || (ptr >= data->smp_start && ptr < data->smp_end)) return;
  descriptor_heap heap = {0};
  dev->get_descriptor_heap_offset(table, 0, 0, &heap, nullptr);
  auto* h = reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle);
  if (!h) return;
  const D3D12_DESCRIPTOR_HEAP_DESC d = h->GetDesc();
  const uint64_t start = h->GetGPUDescriptorHandleForHeapStart().ptr;
  if (d.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
    auto* d3d = reinterpret_cast<ID3D12Device*>(dev->get_native());
    if (!d3d) return;
    const auto inc = d3d->GetDescriptorHandleIncrementSize(d.Type);
    data->srv_heap = h;
    data->srv_start = start;
    data->srv_end = start + uint64_t{d.NumDescriptors} * inc;
  } else if (d.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
    auto* d3d = reinterpret_cast<ID3D12Device*>(dev->get_native());
    if (!d3d) return;
    const auto inc = d3d->GetDescriptorHandleIncrementSize(d.Type);
    data->smp_heap = h;
    data->smp_start = start;
    data->smp_end = start + uint64_t{d.NumDescriptors} * inc;
  }
}

uint64_t RecordingSerial(void* cmd_buf) {
  const auto read = g_cmd_map.Find(cmd_buf, t_last_cmd);
  return read.data ? read.data->key.serial : 0;
}

void* BeginUiAlphaDispatch(void* cmd_buf) {
  t_in_uialpha = true;
  const auto read = g_cmd_map.Find(cmd_buf, t_last_cmd);
  auto* data = read.data;
  if (!data || !data->srv_heap || !data->smp_heap || !data->native_list) return nullptr;
  data->native_list->AddRef();
  return data->native_list;
}

void EndUiAlphaDispatch(void* cmd_buf, void* unwrapped_cmd) {
  struct Exit {
    ~Exit() { t_in_uialpha = false; }
  } exit;
  if (!unwrapped_cmd) return;
  auto* list = static_cast<ID3D12GraphicsCommandList*>(unwrapped_cmd);
  const auto read = g_cmd_map.Find(unwrapped_cmd);
  CommandListData* data = read.data;
  if (!data || data->native_list != list) return;

  ID3D12DescriptorHeap* heaps[2] = {};
  UINT n_heaps = 0;
  ID3D12DescriptorHeap* srv_h = data->srv_heap.Get();
  ID3D12DescriptorHeap* smp_h = data->smp_heap.Get();
  if (srv_h) heaps[n_heaps++] = srv_h;
  if (smp_h) heaps[n_heaps++] = smp_h;
  if (n_heaps > 0) list->SetDescriptorHeaps(n_heaps, heaps);

  static bool logged_restore = false;
  if (!logged_restore) {
    logged_restore = true;
    char msg[240];
    snprintf(msg, sizeof(msg),
             "[DLSS-FG] RestoreCmdList: in=%p raw=%p matched=1 srv=%p smp=%p gfx_rs=%p cmp_rs=%p pso=%p", cmd_buf,
             unwrapped_cmd, static_cast<void*>(srv_h), static_cast<void*>(smp_h),
             reinterpret_cast<void*>(data->gfx.layout.handle), reinterpret_cast<void*>(data->cmp.layout.handle),
             static_cast<void*>(data->last_pso));
    g_part.Log(reshade::log::level::info, msg);
  }

  auto table_in_heaps = [&](uint64_t ptr) -> bool {
    if (ptr == 0) return false;
    if (srv_h && ptr >= data->srv_start && ptr < data->srv_end) return true;
    if (smp_h && ptr >= data->smp_start && ptr < data->smp_end) return true;
    return false;
  };

  if (data->gfx.layout != 0) {
    list->SetGraphicsRootSignature(reinterpret_cast<ID3D12RootSignature*>(data->gfx.layout.handle));
    for (UINT i = 0; i < data->gfx.tables.size(); ++i)
      if (table_in_heaps(data->gfx.tables[i].handle))
        list->SetGraphicsRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{data->gfx.tables[i].handle});
    for (UINT i = 0; i < data->gfx.buffers.size(); ++i) {
      const D3D12_GPU_VIRTUAL_ADDRESS va = data->gfx.buffers[i].address;
      if (va == 0) continue;
      if (data->gfx.buffers[i].type == descriptor_type::constant_buffer) list->SetGraphicsRootConstantBufferView(i, va);
      else if (data->gfx.buffers[i].type == descriptor_type::buffer_shader_resource_view)
        list->SetGraphicsRootShaderResourceView(i, va);
      else if (data->gfx.buffers[i].type == descriptor_type::buffer_unordered_access_view)
        list->SetGraphicsRootUnorderedAccessView(i, va);
    }
    for (UINT i = 0; i < data->gfx.constants.size(); ++i)
      if (!data->gfx.constants[i].empty())
        list->SetGraphicsRoot32BitConstants(i, static_cast<UINT>(data->gfx.constants[i].size()),
                                            data->gfx.constants[i].data(), 0);
  }
  if (data->cmp.layout != 0) {
    list->SetComputeRootSignature(reinterpret_cast<ID3D12RootSignature*>(data->cmp.layout.handle));
    for (UINT i = 0; i < data->cmp.tables.size(); ++i)
      if (table_in_heaps(data->cmp.tables[i].handle))
        list->SetComputeRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{data->cmp.tables[i].handle});
    for (UINT i = 0; i < data->cmp.buffers.size(); ++i) {
      const D3D12_GPU_VIRTUAL_ADDRESS va = data->cmp.buffers[i].address;
      if (va == 0) continue;
      if (data->cmp.buffers[i].type == descriptor_type::constant_buffer) list->SetComputeRootConstantBufferView(i, va);
      else if (data->cmp.buffers[i].type == descriptor_type::buffer_shader_resource_view)
        list->SetComputeRootShaderResourceView(i, va);
      else if (data->cmp.buffers[i].type == descriptor_type::buffer_unordered_access_view)
        list->SetComputeRootUnorderedAccessView(i, va);
    }
    for (UINT i = 0; i < data->cmp.constants.size(); ++i)
      if (!data->cmp.constants[i].empty())
        list->SetComputeRoot32BitConstants(i, static_cast<UINT>(data->cmp.constants[i].size()),
                                           data->cmp.constants[i].data(), 0);
  }
  if (data->last_pso) list->SetPipelineState(data->last_pso);
}

// ---------------------------------------------------------------------------------------------
// Command lists

void OnInitCommandList(command_list* cmd_list) {
  auto* data = ff7r::OwnData<CommandListData>::Create(cmd_list);
  data->native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  data->key = g_cmd_map.Add(cmd_list, data->native_list, data);
}

void OnFinishExecute(command_queue*, command_list* cmd_list) {
  if (auto* data = DataOf(cmd_list)) npcmotion::dlss_fg::EndRecording(data->key.serial, true);
}

void OnDestroyCommandList(command_list* cmd_list) {
  if (auto* data = DataOf(cmd_list)) npcmotion::dlss_fg::EndRecording(data->key.serial, false);
  g_cmd_map.Remove(cmd_list, reinterpret_cast<void*>(cmd_list->get_native()));
  ff7r::OwnData<CommandListData>::Destroy(cmd_list);
}

void OnCloseCommandList(command_list* cmd_list) {
  if (t_last_cmd.list == cmd_list) t_last_cmd = {};
  g_cmd_map.Remove(cmd_list, reinterpret_cast<void*>(cmd_list->get_native()));
}
void OnResetCommandList(command_list* cmd_list) {
  OnCloseCommandList(cmd_list);
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  npcmotion::dlss_fg::EndRecording(data->key.serial, false);
  data->skinned = false;
  data->layout = {0};
  data->tables.clear();
  data->root_cbvs.clear();
  data->view = {};
  data->gbuffer = false;
  data->view_seeks = 0;
  data->last_pso = nullptr;
  data->srv_heap = nullptr;
  data->srv_start = data->srv_end = 0;
  data->smp_heap = nullptr;
  data->smp_start = data->smp_end = 0;
  data->gfx.Clear();
  data->cmp.Clear();
  data->key = g_cmd_map.Add(cmd_list, data->native_list, data);
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline) {
  if (t_in_uialpha) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  if ((stages & (pipeline_stage::vertex_shader | pipeline_stage::pixel_shader | pipeline_stage::compute_shader)) != 0) {
    data->last_pso = reinterpret_cast<ID3D12PipelineState*>(pipeline.handle);
    t_last_cmd = data->key;
  }
  if ((stages & pipeline_stage::vertex_shader) == 0) return;
  // (Most pipelines draw no characters, and this is every bind: what the map said of one is kept.)
  data->skinned = LookupSkin(pipeline.handle, data->registers);
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  if (t_in_uialpha) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  t_last_cmd = data->key;
  device* const dev = cmd_list->get_device();
  for (uint32_t i = 0; i < count; ++i) TrackHeapOfTable(dev, data, tables[i]);
  if ((stages & shader_stage::all_graphics) != 0) {
    if (data->gfx.layout != layout) {
      data->gfx.Clear();
      data->gfx.layout = layout;
    }
    if (data->gfx.tables.size() < first + count) data->gfx.tables.resize(first + count, {0});
    for (uint32_t i = 0; i < count; ++i) data->gfx.tables[first + i] = tables[i];
  }
  if ((stages & shader_stage::compute) != 0) {
    if (data->cmp.layout != layout) {
      data->cmp.Clear();
      data->cmp.layout = layout;
    }
    if (data->cmp.tables.size() < first + count) data->cmp.tables.resize(first + count, {0});
    for (uint32_t i = 0; i < count; ++i) data->cmp.tables[first + i] = tables[i];
  }
  if ((stages & shader_stage::vertex) == 0) return;
  if (data->layout != layout) {
    data->layout = layout;
    data->tables.clear();
    data->root_cbvs.clear();
  }
  if (data->tables.size() < first + count) data->tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) data->tables[first + i] = tables[i];
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  if (t_in_uialpha) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || update.count != 1 || !update.descriptors) return;
  const bool is_buf = update.type == descriptor_type::acceleration_structure ||
                      update.type == descriptor_type::constant_buffer ||
                      update.type == descriptor_type::buffer_shader_resource_view ||
                      update.type == descriptor_type::buffer_unordered_access_view;
  if (is_buf) {
    const auto root = RootBuffer::Decode(update, BufferGpuVa);
    if ((stages & shader_stage::all_graphics) != 0) {
      if (data->gfx.layout != layout) {
        data->gfx.Clear();
        data->gfx.layout = layout;
      }
      if (data->gfx.buffers.size() <= param) data->gfx.buffers.resize(param + 1);
      data->gfx.buffers[param] = root;
    }
    if ((stages & shader_stage::compute) != 0) {
      if (data->cmp.layout != layout) {
        data->cmp.Clear();
        data->cmp.layout = layout;
      }
      if (data->cmp.buffers.size() <= param) data->cmp.buffers.resize(param + 1);
      data->cmp.buffers[param] = root;
    }
  }
  if ((stages & shader_stage::vertex) == 0 || update.type != descriptor_type::constant_buffer) return;
  if (data->layout != layout) {
    data->layout = layout;
    data->tables.clear();
    data->root_cbvs.clear();
  }
  if (data->root_cbvs.size() <= param) data->root_cbvs.resize(param + 1);
  data->root_cbvs[param] = static_cast<const buffer_range*>(update.descriptors)[0];
}

void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values) {
  if (t_in_uialpha) return;
  auto* data = DataOf(cmd_list);
  if (data == nullptr || values == nullptr || count == 0) return;
  auto store = [&](BoundStage& b) {
    if (b.layout != layout) {
      b.Clear();
      b.layout = layout;
    }
    if (b.constants.size() <= param) b.constants.resize(param + 1);
    auto& dst = b.constants[param];
    if (dst.size() < first + count) dst.resize(first + count, 0);
    memcpy(dst.data() + first, values, size_t{count} * 4);
  };
  if ((stages & shader_stage::all_graphics) != 0) store(data->gfx);
  if ((stages & shader_stage::compute) != 0) store(data->cmp);
}

// The number of the frame whose View was read last, on any list; with none read ever, the presents'.
std::atomic<uint32_t> g_view_frame{0};
std::atomic<bool> g_view_read{false};
uint32_t LatestFrame() {
  return g_view_read.load() ? g_view_frame.load() : static_cast<uint32_t>(g_presents.load());
}

// Whether two matrices are those of a camera's View (translated world to view, view to clip without jitter): axes of
// length 1 at right angles, and a projection that gives the depth as w.
bool IsCamera(const float (&view)[16], const float (&clip)[16]) {
  for (int a = 0; a < 3; ++a) {
    for (int b = a; b < 3; ++b) {
      const float dot =
          view[a * 4] * view[b * 4] + view[a * 4 + 1] * view[b * 4 + 1] + view[a * 4 + 2] * view[b * 4 + 2];
      if (!(std::abs(dot - (a == b ? 1.0f : 0.0f)) < 1e-3f)) return false;
    }
  }
  return view[3] == 0 && view[7] == 0 && view[11] == 0 && view[15] == 1 && clip[0] > 0 && clip[5] > 0 && clip[3] == 0 &&
         clip[7] == 0 && clip[11] == 1 && clip[15] == 0;
}

// Reads the frame's number from the View buffer at root parameter `param` and keeps a camera's values (jitter, TAA
// parameters, mip biases, pre-exposure, matrices) for the DLSS hooks, once a View. `known`: the draw's shader names the
// buffer as its View; if not, it is one by its matrices. False: it cannot be read, or is none.
bool TakeView(device* dev, const SkinRegisters& at, const buffer_range& range, uint32_t param, bool known,
              uint32_t* frame) {
  const uint32_t* offsets = at.view_offsets;
  const uint32_t* const end = offsets + std::size(kViewVariables);
  uint32_t first = *std::min_element(offsets, end), last = *std::max_element(offsets, end) + 16;
  const uint32_t* const matrices = at.matrix_offsets;
  if (at.has_matrices) {
    first = std::min({first, matrices[0], matrices[1], matrices[2]});
    last = std::max({last, matrices[0] + 64, matrices[1] + 64, matrices[2] + 16});
  }
  if (at.has_time) {
    first = std::min(first, at.time_offset);
    last = std::max(last, at.time_offset + 4);
  }
  if (at.has_frame) {
    first = std::min(first, at.frame_offset);
    last = std::max(last, at.frame_offset + 4);
  }
  if (!known) {
    const resource_desc desc = dev->get_resource_desc(range.buffer);
    if (desc.type != resource_type::buffer || desc.heap == memory_heap::default_ ||
        range.offset + last > desc.buffer.size)
      return false;
  }
  void* mapped = nullptr;
  if (!dev->map_buffer_region(range.buffer, range.offset + first, last - first, map_access::read_only, &mapped) ||
      mapped == nullptr)
    return false;
  const auto read = [&](void* to, uint32_t offset, size_t size) {
    memcpy(to, static_cast<const uint8_t*>(mapped) + (offset - first), size);
  };
  npcmotion::dlss_probe::ViewValues values;
  float translated_to_view[16] = {};
  if (!known) {
    read(translated_to_view, matrices[0], sizeof(translated_to_view));
    read(values.view_to_clip, matrices[1], sizeof(values.view_to_clip));
    if (!IsCamera(translated_to_view, values.view_to_clip)) {
      dev->unmap_buffer_region(range.buffer);
      return false;
    }
  }
  if (at.has_frame) {
    read(&values.frame, at.frame_offset, sizeof(values.frame));
    g_view_frame = values.frame;
    g_view_read = true;
  } else {
    values.frame = LatestFrame();
  }
  *frame = values.frame;
  read(values.jitter, offsets[0], sizeof(values.jitter));
  read(values.taa_params, offsets[1], sizeof(values.taa_params));
  // A View of the frame with no jitter of its own though the frame has one is not its camera's (a shadow's).
  const bool camera =
      (values.jitter[0] != 0 || values.jitter[1] != 0) || (values.taa_params[2] == 0 && values.taa_params[3] == 0);
  if (!npcmotion::dlss_probe::enabled() || !camera ||
      npcmotion::dlss_probe::HasViewValues(values.frame, values.taa_params)) {
    dev->unmap_buffer_region(range.buffer);
    return true;
  }
  read(&values.mip_bias, offsets[2], sizeof(float));
  read(&values.pre_exposure, offsets[3], sizeof(float));
  read(values.sampler_bias, offsets[4], sizeof(values.sampler_bias));
  if (at.has_matrices) {
    float pre[3];
    read(translated_to_view, matrices[0], sizeof(translated_to_view));
    read(values.view_to_clip, matrices[1], sizeof(values.view_to_clip));
    read(pre, matrices[2], sizeof(pre));
    // Row-major, left-multiplication: [p_world, 1] * WorldToView = [p_world + PreViewTranslation, 1] *
    // TranslatedWorldToView.
    const float* const to_view = translated_to_view;
    memcpy(values.world_to_view, to_view, sizeof(values.world_to_view));
    for (int c = 0; c < 3; ++c) {
      values.world_to_view[12 + c] =
          to_view[12 + c] + pre[0] * to_view[0 + c] + pre[1] * to_view[4 + c] + pre[2] * to_view[8 + c];
    }
    values.world_to_view[15] = 1.0f;
    values.has_matrices = true;
  }
  if (at.has_time) read(&values.world_time, at.time_offset, sizeof(values.world_time));
  dev->unmap_buffer_region(range.buffer);
  npcmotion::dlss_probe::SetViewValues(values);
  static std::once_flag once[2];
  std::call_once(once[known ? 0 : 1], [&] {
    char line[480];
    snprintf(line, sizeof(line),
             "View values read (%s, root parameter %u): frame %u%s, pre-exposure %g, material mip bias %g, texture "
             "bias (%g, %g, %g, %g), jitter sequence %g; world's clock %g s; view matrices %s (WorldToView row 3 %g %g "
             "%g %g; ViewToClipNoAA %g %g %g %g / row 3 %g %g %g %g)",
             known ? "a character's draw" : "another draw into the G-buffer", param, values.frame,
             at.has_frame ? "" : " (by the presents: no View_FrameNumber)", values.pre_exposure, values.mip_bias,
             values.sampler_bias[0], values.sampler_bias[1], values.sampler_bias[2], values.sampler_bias[3],
             values.taa_params[1], values.world_time, values.has_matrices ? "read" : "not in the shader's reflection",
             values.world_to_view[12], values.world_to_view[13], values.world_to_view[14], values.world_to_view[15],
             values.view_to_clip[0], values.view_to_clip[5], values.view_to_clip[10], values.view_to_clip[11],
             values.view_to_clip[12], values.view_to_clip[13], values.view_to_clip[14], values.view_to_clip[15]);
    g_part.Log(reshade::log::level::info, line);
  });
  return true;
}

// A frame with no character in it has a camera too. (Until 2026-12-25 Views were read at skinned draws alone: a shot of
// a beach was reconstructed with the camera and the pre-exposure of the shot before.) What fills the G-buffer has the
// View among its root constant buffers, whatever it draws: a list's first such draws are asked, until one has it.
void SeekView(command_list* cmd_list, CommandListData& data) {
  constexpr uint32_t kSeeks = 8;
  if (!data.gbuffer || data.view.buffer != 0 || data.view_seeks == kSeeks || !npcmotion::dlss_probe::enabled()) return;
  const SkinRegisters* const at = ViewPlaces();
  if (at == nullptr) return;
  ++data.view_seeks;
  for (size_t i = 0; i < data.gfx.buffers.size(); ++i) {
    const RootBuffer& b = data.gfx.buffers[i];
    if (b.type != descriptor_type::constant_buffer || b.range.buffer == 0) continue;
    if (!TakeView(cmd_list->get_device(), *at, b.range, static_cast<uint32_t>(i), false, &data.view_frame)) continue;
    data.view = b.range;
    return;
  }
}

// The number of the frame a skinned draw belongs to, from the View buffer bound to it (TakeView). Where that cannot be
// read: the number read last, on any list.
uint32_t FrameOf(device* dev, const ff7r::Layouts& layouts, CommandListData& data) {
  using npcmotion::dlss_probe::ViewFailure;
  const auto unread = [&](ViewFailure why) {
    npcmotion::dlss_probe::CountViewFailure(why);
    return LatestFrame();
  };
  if (!data.registers.has_view) return unread(ViewFailure::kNoReflection);
  uint32_t param = 0;
  if (!layouts.LocateRootConstantBuffer(data.layout, shader_stage::vertex, data.registers.view.reg,
                                        data.registers.view.space, &param)) {
    static std::once_flag once;
    std::call_once(once, [&] {
      g_part.Log(reshade::log::level::warning, "View buffer b" + std::to_string(data.registers.view.reg) + " space" +
                                                   std::to_string(data.registers.view.space) +
                                                   " is no root descriptor of the draw's root signature, " +
                                                   layouts.Describe(data.layout));
    });
    return unread(ViewFailure::kNoRootParameter);
  }
  if (param >= data.root_cbvs.size() || data.root_cbvs[param].buffer == 0) return unread(ViewFailure::kNotBound);
  const buffer_range range = data.root_cbvs[param];
  if (range.buffer == data.view.buffer && range.offset == data.view.offset) return data.view_frame;
  if (!TakeView(dev, data.registers, range, param, true, &data.view_frame)) return unread(ViewFailure::kMapFailed);
  data.view = range;
  return data.view_frame;
}

// Looks up the view in a vertex-stage shader register and the bone buffer it shows.
bool ResolveBones(device* dev, const ff7r::Layouts& layouts, const npcmotion::DescriptorMirror& mirror,
                  const CommandListData& data, const ff7r::Binding& reg, ff7r::Layouts::Slot* slot, resource_view* view,
                  BoneBuffer* buffer) {
  if (!layouts.LocateShaderResource(data.layout, data.tables, shader_stage::vertex, reg.reg, reg.space, slot))
    return false;
  descriptor_heap heap = {0};
  uint32_t offset = 0;
  dev->get_descriptor_heap_offset(data.tables[slot->param], slot->binding, 0, &heap, &offset);
  *view = mirror.View(heap, offset);
  if (*view == 0) return false;
  const resource res = dev->get_resource_from_view(*view);
  if (res == 0) return false;
  const resource_view_desc desc = dev->get_resource_view_desc(*view);
  buffer->resource = res.handle;
  buffer->offset = desc.buffer.offset;
  return true;
}

void FixDraw(command_list* cmd_list) {
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
  if (!data->skinned) {
    SeekView(cmd_list, *data);
    return;
  }
  device* const dev = cmd_list->get_device();
  const ff7r::Layouts* layouts = ff7r::Layouts::Of(dev);
  const auto* mirror = npcmotion::DescriptorMirror::Of(dev);
  if (layouts == nullptr || mirror == nullptr) return;
  const uint32_t frame = FrameOf(dev, *layouts, *data);

  ff7r::Layouts::Slot current_slot, previous_slot;
  resource_view current_view = {0}, previous_view = {0};
  BoneBuffer current, previous;
  const bool resolved =
      ResolveBones(dev, *layouts, *mirror, *data, data->registers.current, &current_slot, &current_view, &current) &&
      ResolveBones(dev, *layouts, *mirror, *data, data->registers.previous, &previous_slot, &previous_view, &previous);
  if (!bones.Record(frame, g_presents, resolved, current, previous)) return;
  if (!g_enabled) return;
  const descriptor_table_update update = {data->tables[previous_slot.param],     previous_slot.binding, 0, 1,
                                          descriptor_type::shader_resource_view, &current_view};
  dev->update_descriptor_tables(1, &update);
}

bool OnDraw(command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  FixDraw(cmd_list);
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  FixDraw(cmd_list);
  return false;
}

// The environment's draws: mesh shaders, nearly all by ExecuteIndirect. (What skins characters is never among them.)
void SeekViewAtMeshes(command_list* cmd_list) {
  if (auto* data = DataOf(cmd_list)) SeekView(cmd_list, *data);
}

bool OnDispatchMesh(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  SeekViewAtMeshes(cmd_list);
  return false;
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command, resource, uint64_t, uint32_t, uint32_t) {
  SeekViewAtMeshes(cmd_list);
  return false;
}

// ---------------------------------------------------------------------------------------------
// Ray Reconstruction's G-buffer (ray_reconstruction.hpp)

// ReShade's texture usages carry D3D12's resource state bits; undefined and general are D3D12's COMMON.
uint32_t D3D12State(resource_usage usage) {
  const auto bits = static_cast<uint32_t>(usage);
  return bits == 0 || (bits & 0x80000000u) != 0 ? 0u : bits;
}

bool IsColor8(format f) {
  return f == format::r8g8b8a8_unorm || f == format::r8g8b8a8_unorm_srgb || f == format::b8g8r8a8_unorm ||
         f == format::b8g8r8a8_unorm_srgb;
}

// The base pass binds the scene colour and GBufferA to E (and the velocity) together; GBufferA to C are the second to
// fourth targets in Unreal's order. The first distinct sets of four or more targets are logged, to check that.
void OnBindRenderTargets(command_list* cmd_list, uint32_t count, const resource_view* rtvs, resource_view) {
  auto* data = DataOf(cmd_list);
  if (data != nullptr) data->gbuffer = false;
  if (count < 4 || rtvs == nullptr || !npcmotion::dlss_probe::enabled()) return;
  device* const dev = cmd_list->get_device();
  format formats[8] = {};
  const uint32_t n = std::min(count, 8u);
  for (uint32_t i = 0; i < n; ++i)
    formats[i] = rtvs[i] != 0 ? dev->get_resource_view_desc(rtvs[i]).format : format::unknown;
  const bool gbuffer_a =
      formats[1] == format::r10g10b10a2_unorm || formats[1] == format::r16g16b16a16_float || IsColor8(formats[1]);
  const bool gbuffer =
      gbuffer_a && IsColor8(formats[2]) && IsColor8(formats[3]) && rtvs[1] != 0 && rtvs[2] != 0 && rtvs[3] != 0;
  if (data != nullptr) data->gbuffer = gbuffer;
  if (!npcmotion::rr::wanted()) return;
  {
    static std::mutex mutex;
    static std::vector<uint64_t> seen;
    uint64_t signature = count;
    for (uint32_t i = 0; i < n; ++i) signature = signature * 131 + static_cast<uint32_t>(formats[i]);
    std::lock_guard lock(mutex);
    if (seen.size() < 12 && std::find(seen.begin(), seen.end(), signature) == seen.end()) {
      seen.push_back(signature);
      std::string line = "Render targets bound together: " + std::to_string(count) + " (formats";
      for (uint32_t i = 0; i < n; ++i) line += " " + std::to_string(static_cast<uint32_t>(formats[i]));
      const resource first = rtvs[0] != 0 ? dev->get_resource_from_view(rtvs[0]) : resource{0};
      if (first != 0) {
        const resource_desc d = dev->get_resource_desc(first);
        line += "; the first is " + std::to_string(d.texture.width) + "x" + std::to_string(d.texture.height);
      }
      g_part.Log(reshade::log::level::info, line + ")");
    }
  }
  if (!gbuffer) return;
  npcmotion::rr::OnGBuffer(reinterpret_cast<ID3D12Resource*>(dev->get_resource_from_view(rtvs[1]).handle),
                           reinterpret_cast<ID3D12Resource*>(dev->get_resource_from_view(rtvs[2]).handle),
                           reinterpret_cast<ID3D12Resource*>(dev->get_resource_from_view(rtvs[3]).handle),
                           static_cast<uint32_t>(formats[1]), static_cast<uint32_t>(formats[2]),
                           static_cast<uint32_t>(formats[3]));
}

void OnBarrier([[maybe_unused]] command_list* commands, uint32_t count, const resource* resources,
               const resource_usage* old_states, const resource_usage* new_states) {
  if (t_in_uialpha) return;
  const bool rr_on = npcmotion::rr::wanted();
  for (uint32_t i = 0; i < count; ++i) {
    const void* res = reinterpret_cast<const void*>(resources[i].handle);
    const uint32_t prev = D3D12State(old_states[i]);
    const uint32_t next = D3D12State(new_states[i]);
    npcmotion::dlss_fg::OnBarrier(reinterpret_cast<void*>(commands->get_native()), res, prev, next);
#ifdef FF7_MARKER_TRIAL
    uint64_t options = 0;
    uint32_t rate = 0;
    if (prev == D3D12_RESOURCE_STATE_RENDER_TARGET && next == 0xc0 &&
        npcmotion::dlss_fg::TrialSlate(res, options, rate)) {
      auto* texture = reinterpret_cast<ID3D12Resource*>(resources[i].handle);
      auto desc = texture->GetDesc();
      auto* data = DataOf(commands);
      if (marker_trial::Supported(desc.Width, desc.Height) && desc.Format == DXGI_FORMAT_B8G8R8A8_TYPELESS && data &&
          data->native_list) {
        std::lock_guard guard(marker_trial::lock);
        if (marker_trial::backWidth == desc.Width && marker_trial::backHeight == desc.Height &&
            marker_trial::trial.Init(data->native_list)) {
          t_in_uialpha = true;
          marker_trial::trial.Observe(options, rate, FF7NM_CameraCuts(), FF7NM_InCameraCut());
          marker_trial::trial.Run(data->native_list, texture, D3D12_RESOURCE_STATES(next), true);
          EndUiAlphaDispatch(data->native_list, data->native_list);
        }
      }
    }
#endif
    if (rr_on) npcmotion::rr::OnBarrier(res, prev, next);
  }
}

bool OnClearRenderTargetView(command_list* cmd_list, resource_view rtv, const float color[4], uint32_t, const rect*) {
  if (cmd_list && rtv.handle != 0) {
    auto* data = DataOf(cmd_list);
    if (!data) return false;
    t_last_cmd = data->key;
    const resource res = cmd_list->get_device()->get_resource_from_view(rtv);
    if (res.handle != 0) npcmotion::dlss_fg::OnClearRtv(data->key.serial, reinterpret_cast<void*>(res.handle), color);
  }
  return false;
}

}  // namespace

void SetMotionDispatchHooks() {
  npcmotion::dlss_fg::SetDispatchHooks(BeginUiAlphaDispatch, EndUiAlphaDispatch, RecordingSerial);
}

void RegisterMotion() {
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
  reshade::register_event<reshade::addon_event::finish_execute_command_list>(OnFinishExecute);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::dispatch_mesh>(OnDispatchMesh);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTargetView);
  reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
}

}  // namespace npcmotion::runtime
