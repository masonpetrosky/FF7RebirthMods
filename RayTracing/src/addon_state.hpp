// The FF7 Rebirth Ray Tracing add-on's state and what its source files share (addon.cpp: the registration, the
// settings, the device, the present and the log; addon_pipelines.cpp: which of the game's pipelines are which;
// addon_lists.cpp: each command list's bindings, and putting the game's compute state back; addon_passes.cpp: our work
// at the game's environment passes, character and prop draws and the sun's draw). Not for other files.
// SPDX-License-Identifier: MIT

#pragma once

#include <reshade.hpp>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "capture_manager.hpp"
#include "descriptors.hpp"
#include "dxil_names.hpp"
#include "game_passes.hpp"
#include "shader_reflection.hpp"
#include "sun_pass.hpp"
#include "view_layout.h"

namespace ff7rt::addon {

using namespace reshade::api;

namespace fs = std::filesystem;

inline ff7rt::ShaderReflection g_reflection;

inline UINT g_srv_increment = 0;

inline ff7rt::capture::Manager g_manager;

inline std::atomic<bool> g_manager_ready{false};

// Stage 2: our sun shadows (SunShadows in the ini: on at the start), switched by SunShadowsKey.
inline ff7rt::sun::Pass g_sun_pass;

inline std::mutex g_sun_mutex;  // the pass's pipelines and render target views

inline std::atomic<bool> g_sun_ready{false}, g_sun_enabled{true};

inline float g_normal_bias = 2.0f, g_normal_scale = 0.002f, g_light_bias = 1.0f, g_hair_bias = 8.0f;

inline void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("FF7 Rebirth Ray Tracing: " + message).c_str());
}

inline uint64_t Now() {
  LARGE_INTEGER value;
  QueryPerformanceCounter(&value);
  return static_cast<uint64_t>(value.QuadPart);
}

// Our callbacks' time by kind (the log's line per window): a pipeline's creation, a culling chain dispatch, a base
// pass or masked prepass dispatch, a character's or prop's draw, the sun's draw, a list's close, its submission, the
// present. The manager's own times under its lock are in its report.
enum CallbackKind : int { kCbPipeline, kCbChain, kCbEnvironment, kCbDraw, kCbSun, kCbClose, kCbSubmit, kCbPresent, kCbKinds };

inline std::atomic<uint64_t> g_callback_ticks[kCbKinds];

struct Timer {
  explicit Timer(CallbackKind k) : kind(k), start(Now()) {}
  ~Timer() { g_callback_ticks[kind].fetch_add(Now() - start, std::memory_order_relaxed); }
  CallbackKind kind;
  uint64_t start;
};

enum class Draw : uint8_t { none, skinned, gpu_scene };

// Where a skinned or GPU scene pipeline's vertex shader finds what our passes read (docs/recon.md, "Characters and
// other vertex-shader draws"): the vertex streams' slots and offsets from its input layout, the registers of its
// BoneMatrices or View_PrimitiveSceneData and of its View and Primitive constant buffers from reflection.
struct DrawLayout {
  bool ok = false;
  uint32_t pos_slot = 0xFF;                     // ATTRIBUTE0: float3 positions at offset 0 of their own stream
  uint32_t skin_slot = 0xFF, index_at = 0xFF, weight_at = 0xFF, extra_index_at = 0xFF, extra_weight_at = 0xFF;
  uint32_t id_slot = 0xFF, id_offset = 0;       // ATTRIBUTE13: the primitive ID per instance
  uint32_t uv_slot = 0xFF, uv_at = 0;           // ATTRIBUTE5: the first UV channel, R16G16_FLOAT
  ff7rt::Binding srv, view, primitive{0xFF, 0};
  ff7rt::Binding mask{0xFF, 0};                 // the pixel shader's Material_Texture2D_5 (a masked material's mask)
};

// Where our sun pass reads the game's bindings at the sun's draw: its pixel shader's scene depth, G-buffers A and B,
// View and DeferredLightUniforms.
struct SunLayout {
  ff7rt::Binding depth{0xFF, 0}, gbuffer_a{0xFF, 0}, gbuffer_b{0xFF, 0}, view{0xFF, 0}, light{0xFF, 0};
};

struct PipelineInfo {
  ff7rt::PassKind pass = ff7rt::PassKind::kNone;
  Draw draw = Draw::none;
  bool shadow_depth = false;   // a shadow depth pass's vertex shader (binds ShadowDepthPass)
  bool shadow_masked = false;  // ... with a pixel shader that cuts it out by Material_Texture2D_5
  bool sun_projection = false;  // projects the sun's shadow maps into the light attenuation texture's .x and .y
  bool sun_light = false;       // the sun's light draw: a full-screen rectangle with the deferred light pixel shader
  DrawLayout layout;
  SunLayout sun;
};

inline std::shared_mutex g_pipelines_mutex;

inline std::unordered_map<uint64_t, PipelineInfo> g_pipelines;

inline std::atomic<uint32_t> g_known_passes[ff7rt::kPassKinds];

inline std::atomic<uint32_t> g_known_draws[3];

inline std::atomic<uint32_t> g_known_shadow_depth{0};

inline std::atomic<uint32_t> g_known_sun_projections{0}, g_known_sun_lights{0}, g_sun_layouts_unknown{0};

inline std::atomic<uint32_t> g_unmatched{0};  // shaders with an environment pass's names whose declarations differ

inline std::mutex g_unmatched_mutex;

inline std::string g_unmatched_why;

inline std::atomic<uint32_t> g_draw_layouts_unknown{0};

struct RootBuffer {
  descriptor_type type = descriptor_type::sampler;  // sampler = not set
  buffer_range range = {};
};

struct Bound {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
  std::vector<RootBuffer> buffers;
  std::vector<std::vector<uint32_t>> constants;

  void Use(pipeline_layout l) {
    if (layout == l) return;
    layout = l;
    tables.clear();
    buffers.clear();
    constants.clear();
  }
};

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  bool usable = false;  // a direct or compute list (not a bundle or copy list)
  PipelineInfo current;
  uint64_t current_pipeline = 0;
  Bound graphics;
  Bound compute;
  uint64_t dsv = 0;  // the depth-stencil view bound for drawing
  uint32_t render_targets = 0;  // bound for drawing (the base pass binds the G-buffer: seven)
  uint32_t rtv_count = 0;       // the render target views as bound (CPU descriptor handles), for our sun pass
  uint64_t rtvs[8] = {};
  bool in_render_pass = false;
  D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;  // as set in this list
  // The light attenuation texture: the render target of the sun's shadow projections in this list, its state
  // followed through the list's barriers from there.
  ID3D12Resource* attenuation = nullptr;
  D3D12_RESOURCE_STATES attenuation_state = D3D12_RESOURCE_STATE_COMMON;
  // The last View constant buffer read in this list (a base pass dispatch's, a character's or prop's, the sun's) and
  // the frame and view it belongs to (ViewIdentityOf: read once per address).
  uint64_t view_address = 0, view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
  struct VertexBuffer {
    uint64_t buffer = 0, offset = 0;
    uint32_t stride = 0;
  };
  VertexBuffer vertex_buffers[16];
  VertexBuffer index_buffer;  // stride: the index size
  ff7rt::capture::ListWork work;
};

inline std::atomic<uint64_t> g_runs[ff7rt::kPassKinds];

inline std::atomic<uint64_t> g_draws[3];

inline std::atomic<uint64_t> g_restores{0};

inline std::atomic<uint64_t> g_skipped_restore{0};

inline std::atomic<uint64_t> g_skipped_bindings{0};

inline std::mutex g_skip_mutex;

inline std::string g_skip_why;

inline std::atomic<uint64_t> g_view_frames_unread{0};  // Views not CPU-readable (ViewIdentityOf, addon_passes.cpp)

inline std::atomic<uint64_t> g_draws_recorded{0};

inline std::atomic<uint64_t> g_draws_skipped{0};

inline std::atomic<uint64_t> g_draws_not_casting{0};  // recorded draws whose section no shadow pass draws

inline std::atomic<uint64_t> g_draws_shadow{0};  // recorded draws of the shadow passes (casters, in view or not)

inline std::atomic<uint64_t> g_draws_noncasting_left_out{0};  // base pass draws of non-casters with no check wanted

// What casts the game's shadows (docs/recon.md, "What casts the game's shadows"): the sections (index buffer, first
// index, index count) its shadow depth passes draw. A base pass section none of them drew stays out of our sun's
// rays, as the game leaves it out of its shadow maps (faces, eyes, lashes, its lamp posts). Kept for the session:
// a frame's shadow passes may be recorded after its base pass, on other threads.
inline std::mutex g_casters_mutex;

inline std::unordered_map<uint64_t, uint8_t> g_casters;

inline std::atomic<uint64_t> g_caster_draws{0};

inline std::atomic<uint64_t> g_draws_masked{0};  // recorded draws given their mask

inline std::mutex g_draw_skip_mutex;

inline std::string g_draw_skip_why;

inline std::atomic<uint64_t> g_sun_projection_draws{0}, g_sun_draws{0}, g_sun_passes{0}, g_sun_skipped{0};

inline std::mutex g_sun_skip_mutex;

inline std::string g_sun_skip_why;

// In addon_pipelines.cpp.
void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline);
void OnDestroyPipeline(device*, pipeline pipeline);

// In addon_lists.cpp.
void OnInitCommandList(command_list* cmd_list);
void OnDestroyCommandList(command_list* cmd_list);
void OnResetCommandList(command_list* cmd_list);
void OnBindRenderTargetsAndDepthStencil(command_list* cmd_list, uint32_t count, const resource_view* rtvs,
                                        resource_view dsv);
void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values);
void OnBindVertexBuffers(command_list* cmd_list, uint32_t first, uint32_t count, const resource* buffers,
                         const uint64_t* offsets, const uint32_t* strides);
void OnBindIndexBuffer(command_list* cmd_list, resource buffer, uint64_t offset, uint32_t index_size);
bool OnBeginRenderPass(command_list* cmd_list, uint32_t count, const render_pass_render_target_desc* rts,
                       const render_pass_depth_stencil_desc* ds, render_pass_flags);
bool OnEndRenderPass(command_list* cmd_list);
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage*,
               const resource_usage* new_states);
void OnBindPipeline(command_list* cmd_list, pipeline_stage, pipeline pipeline);
void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*);
void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update);
void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values);
D3D12_GPU_VIRTUAL_ADDRESS Address(const buffer_range& range);
bool CanRestore(const ff7rt::Descriptors& descriptors, const Bound& bound, std::string* why,
                const char* stage = "compute");
void RestoreCompute(ID3D12GraphicsCommandList* list, const Bound& bound);
ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle);
bool MakeBindings(device* dev, const ff7rt::Descriptors& descriptors, const Bound& bound, ff7rt::PassKind kind,
                  shader_stage stage, ff7rt::survey::GameBindings* game, ID3D12DescriptorHeap** heap,
                  std::string* why);

// In addon_passes.cpp.
bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t);
bool OnDispatchMesh(command_list* cmd_list, uint32_t, uint32_t, uint32_t);
bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t);
bool OnDraw(command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t);
bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance);
void OnCloseCommandList(command_list* cmd_list);
void OnExecuteCommandList(command_queue* queue, command_list* cmd_list);

}  // namespace ff7rt::addon
