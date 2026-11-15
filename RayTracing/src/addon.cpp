// FF7 Rebirth Ray Tracing, stage 2 build 1 (docs/plan.md, "Stage 2 in game"): ray-traced sun shadows in the game's
// picture, on top of stage 1's capture of the scene:
// - every frame the characters and props are kept and refit, the environment's instances written at the first base
//   pass close, and at the sun's draw (the directional light's deferred pixel shader over the screen) the frame's TLAS
//   is built and our pass (sun_pass.hpp) writes our visibility into the light attenuation texture's .x and .y, which
//   the sun's draw reads, after which the game's state is put back. The texture is the render target of the sun's
//   shadow projections (pixel shaders with ShadowDepthTexture or StaticShadowDepthTileData writing .x and .y), its
//   state followed through the list's barriers. SunShadowsKey (Delete, M4 on the user's keyboard) switches between
//   ours and the game's;
// The environment capture runs inside the game's command lists (capture_manager.hpp) and logs to ReShade.log every
// LogSeconds:
// - the game's environment passes, recognized by reflection (game_passes.hpp): the culling, LOD and meshlet passes of
//   each view's culling chain and the base pass's mesh shaders; skinned and GPU-scene draws by name, for the counts;
// - at a culling-chain dispatch (every SurveyEvery frames, and while copies are pending) our survey and copies are
//   recorded just before the game's dispatch, through the game's own tables of that dispatch, and then the game's
//   compute root signature, every root argument it set in that command list and its pipeline are put back. This runs
//   only when every root buffer the game set is known (ReShade reports one only when it can resolve its address);
// - at a base pass dispatch its tables, scene depth and View are kept, and when the game closes that command list:
//   the survey, the sizes and decodes of captured groups through those tables, the cuts and BLAS builds due, and once
//   per window the check: the TLAS over every captured group, and rays through the game's depth samples against it
//   (the depth plane is read in the state the base pass keeps it in; a barrier on it after the dispatch skips it);
// - readbacks through fences we signal at present on the queues that ran our lists.
// SPDX-License-Identifier: MIT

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

using namespace reshade::api;

namespace {

namespace fs = std::filesystem;

ff7rt::ShaderReflection g_reflection;
std::string g_reflection_error;
fs::path g_ini_path;
double g_log_seconds = 10.0;
bool g_capture_enabled = true;
ff7rt::capture::Settings g_settings;
fs::path g_dump_folder;  // DumpFolder: the check's distances are written there (empty: not)
UINT g_srv_increment = 0;
ff7rt::capture::Manager g_manager;
std::atomic<bool> g_manager_ready{false};
// Stage 2: our sun shadows (SunShadows in the ini: on at the start), switched by SunShadowsKey.
ff7rt::sun::Pass g_sun_pass;
std::mutex g_sun_mutex;  // the pass's pipelines and render target views
std::atomic<bool> g_sun_ready{false}, g_sun_enabled{true};
int g_sun_key = VK_DELETE;
float g_normal_bias = 2.0f, g_normal_scale = 0.002f, g_light_bias = 1.0f, g_hair_bias = 8.0f;

void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("FF7 Rebirth Ray Tracing: " + message).c_str());
}

int ReadIniInt(const wchar_t* key, int fallback) {
  return static_cast<int>(GetPrivateProfileIntW(L"FF7RebirthRayTracing", key, fallback, g_ini_path.c_str()));
}

float ReadIniFloat(const wchar_t* key, float fallback) {
  wchar_t text[64] = {};
  GetPrivateProfileStringW(L"FF7RebirthRayTracing", key, L"", text, 64, g_ini_path.c_str());
  wchar_t* end = nullptr;
  const float value = wcstof(text, &end);
  return end != text ? value : fallback;
}

uint64_t Now() {
  LARGE_INTEGER value;
  QueryPerformanceCounter(&value);
  return static_cast<uint64_t>(value.QuadPart);
}

double Frequency() {
  LARGE_INTEGER value;
  QueryPerformanceFrequency(&value);
  return static_cast<double>(value.QuadPart);
}

// Our callbacks' time by kind (the log's line per window): a pipeline's creation, a culling chain dispatch, a base
// pass or masked prepass dispatch, a character's or prop's draw, the sun's draw, a list's close, its submission, the
// present. The manager's own times under its lock are in its report.
enum CallbackKind : int { kCbPipeline, kCbChain, kCbEnvironment, kCbDraw, kCbSun, kCbClose, kCbSubmit, kCbPresent, kCbKinds };
std::atomic<uint64_t> g_callback_ticks[kCbKinds];
struct Timer {
  explicit Timer(CallbackKind k) : kind(k), start(Now()) {}
  ~Timer() { g_callback_ticks[kind].fetch_add(Now() - start, std::memory_order_relaxed); }
  CallbackKind kind;
  uint64_t start;
};

// ---------------------------------------------------------------------------------------------
// Pipelines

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

std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;
std::atomic<uint32_t> g_known_passes[ff7rt::kPassKinds];
std::atomic<uint32_t> g_known_draws[3];
std::atomic<uint32_t> g_known_shadow_depth{0};
std::atomic<uint32_t> g_known_sun_projections{0}, g_known_sun_lights{0}, g_sun_layouts_unknown{0};
std::atomic<uint32_t> g_unmatched{0};  // shaders with an environment pass's names whose declarations differ
// A game pipeline left alone because a declaration our passes read differs (a View member elsewhere): the first few
// logged.
std::atomic<uint32_t> g_layout_notes{0};
void NoteLayout(const char* what, const std::string& why) {
  if (g_layout_notes++ < 8) Log(reshade::log::level::warning, std::string(what) + " left alone: " + why + ".");
}
std::mutex g_unmatched_mutex;
std::string g_unmatched_why;

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

PipelineInfo Classify(pipeline_subobject_type type, const shader_desc& s) {
  PipelineInfo info;
  const auto has = [&](const char* name) { return ff7rt::ContainsName(s.code, s.code_size, name); };
  const bool candidate =
      (type == pipeline_subobject_type::mesh_shader && has("BatchedMeshletsOffset0")) ||
      (type == pipeline_subobject_type::compute_shader &&
       (has("NumCulledControlPointsSRV") || has("MeshletLODHierarchyNodesSRVs") || has("MeshletGroupIndicesSRVs")));
  if (candidate) {
    std::string why;
    info.pass = ff7rt::ClassifyPass(g_reflection, s.code, s.code_size, &why);
    if (info.pass == ff7rt::PassKind::kNone && !why.empty()) {
      ++g_unmatched;
      std::lock_guard lock(g_unmatched_mutex);
      g_unmatched_why = why;
    }
  } else if (type == pipeline_subobject_type::vertex_shader) {
    info.shadow_depth = has("ShadowDepthPass");
    if (has("PreviousBoneMatrices"))
      info.draw = Draw::skinned;
    else if (has("View_PrimitiveSceneData"))
      info.draw = Draw::gpu_scene;
  }
  return info;
}

uint32_t FormatBytes(format f) {
  switch (f) {
    case format::r32g32b32a32_float: case format::r32g32b32a32_uint: case format::r32g32b32a32_sint: return 16;
    case format::r32g32b32_float: case format::r32g32b32_uint: case format::r32g32b32_sint: return 12;
    case format::r32g32_float: case format::r32g32_uint: case format::r32g32_sint: case format::r16g16b16a16_float:
    case format::r16g16b16a16_unorm: case format::r16g16b16a16_snorm: case format::r16g16b16a16_uint:
    case format::r16g16b16a16_sint: return 8;
    case format::r16g16_float: case format::r16g16_unorm: case format::r16g16_snorm: case format::r16g16_uint:
    case format::r16g16_sint: case format::r8g8b8a8_unorm: case format::r8g8b8a8_snorm: case format::r8g8b8a8_uint:
    case format::r8g8b8a8_sint: case format::r10g10b10a2_unorm: case format::r10g10b10a2_uint:
    case format::b8g8r8a8_unorm: case format::r32_float: case format::r32_uint: case format::r32_sint: return 4;
    default: return 0;
  }
}

DrawLayout DrawLayoutOf(Draw draw, uint32_t count, const pipeline_subobject* subobjects) {
  DrawLayout l;
  const shader_desc* vs = nullptr;
  const shader_desc* ps = nullptr;
  const input_element* elements = nullptr;
  uint32_t element_count = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::input_layout) {
      elements = static_cast<const input_element*>(subobjects[i].data);
      element_count = subobjects[i].count;
    }
  }
  if (vs == nullptr || elements == nullptr) return l;
  uint32_t next[16] = {};
  for (uint32_t i = 0; i < element_count; ++i) {
    const input_element& e = elements[i];
    if (e.buffer_binding >= 16) continue;
    const uint32_t offset = e.offset == 0xFFFFFFFFu ? next[e.buffer_binding] : e.offset;  // append aligned
    next[e.buffer_binding] = offset + FormatBytes(e.format);
    if (e.semantic == nullptr || _stricmp(e.semantic, "ATTRIBUTE") != 0) continue;
    switch (e.semantic_index) {
      case 0:
        if (e.format == format::r32g32b32_float && offset == 0) l.pos_slot = e.buffer_binding;
        break;
      case 3:
        if (e.format == format::r8g8b8a8_uint) l.skin_slot = e.buffer_binding, l.index_at = offset;
        break;
      case 4:
        if (e.format == format::r8g8b8a8_unorm) l.weight_at = offset;
        break;
      case 5:
        if (e.format == format::r16g16_float) l.uv_slot = e.buffer_binding, l.uv_at = offset;
        break;
      case 14:
        if (e.format == format::r8g8b8a8_uint) l.extra_index_at = offset;
        break;
      case 15:
        if (e.format == format::r8g8b8a8_unorm) l.extra_weight_at = offset;
        break;
      case 13:
        if (e.format == format::r32_uint && e.instance_step_rate != 0) l.id_slot = e.buffer_binding, l.id_offset = offset;
        break;
      default:
        break;
    }
  }
  // Four influences: the extra ones alias the first.
  if (l.extra_index_at == l.index_at || l.extra_weight_at == l.weight_at) l.extra_index_at = l.extra_weight_at = 0xFF;
  // One parse of the shader for all the names (pipelines are created while the game runs).
  const char* names[3] = {draw == Draw::skinned ? "BoneMatrices" : "View_PrimitiveSceneData", "View", "Primitive"};
  ff7rt::ResourceInfo infos[3];
  if (!g_reflection.DescribeResources(vs->code, vs->code_size, names, draw == Draw::skinned ? 3 : 2, infos)) return l;
  l.srv = infos[0].binding;
  l.view = infos[1].binding;
  if (draw == Draw::skinned) l.primitive = infos[2].binding;
  // The View members read where it is bound: its translation (draw_geometry.hlsl) and frame (ViewIdentityOf).
  std::string why;
  if (!ff7rt::ViewLayoutMatches(g_reflection, vs->code, vs->code_size,
                                ff7rt::kViewPreViewTranslation | ff7rt::kViewStateFrameIndex, &why)) {
    NoteLayout(draw == Draw::skinned ? "A skinned draw's pipeline" : "A GPU scene draw's pipeline", why);
    return l;
  }
  // A masked material's mask, used when the game's shadow pass cuts this section out (RecordDraw).
  if (ps != nullptr && ff7rt::ContainsName(ps->code, ps->code_size, "Material_Texture2D_5")) {
    ff7rt::ResourceInfo mask;
    if (g_reflection.DescribeResource(ps->code, ps->code_size, "Material_Texture2D_5", &mask)) l.mask = mask.binding;
  }
  l.ok = l.pos_slot != 0xFF && (draw == Draw::skinned ? l.skin_slot != 0xFF && l.weight_at != 0xFF
                                                       : l.id_slot != 0xFF);
  return l;
}

std::atomic<uint32_t> g_draw_layouts_unknown{0};

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline) {
  const Timer timer(kCbPipeline);
  PipelineInfo info;
  bool shadow_depth = false;
  for (uint32_t i = 0; i < count && info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none; ++i)
    if (const shader_desc* s = Shader(subobjects[i])) {
      info = Classify(subobjects[i].type, *s);
      shadow_depth = shadow_depth || info.shadow_depth;
    }
  info.shadow_depth = shadow_depth;
  if (shadow_depth)
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader)
        if (const shader_desc* ps = Shader(subobjects[i]))
          info.shadow_masked = ff7rt::ContainsName(ps->code, ps->code_size, "Material_Texture2D_5");
  // A prepass mesh shader is the masked prepass only with a pixel shader that reads the masks (the opaque prepass's
  // reads none).
  if (info.pass == ff7rt::PassKind::kMasked) {
    const shader_desc* ps = nullptr;
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    std::string why;
    if (ps == nullptr || !ff7rt::MatchesPixelShader(g_reflection, info.pass, ps->code, ps->code_size, &why))
      info.pass = ff7rt::PassKind::kNone;
  }
  // The sun's shadow projections and its light draw (stage 2): by their shaders' names, and the projections by their
  // blend state too (the sun's write .x and .y; local lights' shadows .z and .w).
  {
    const shader_desc* vs = nullptr;
    const shader_desc* ps = nullptr;
    const blend_desc* blend = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].data != nullptr)
        blend = static_cast<const blend_desc*>(subobjects[i].data);
    }
    if (ps != nullptr) {
      const auto ps_has = [&](const char* name) { return ff7rt::ContainsName(ps->code, ps->code_size, name); };
      const uint8_t mask = blend != nullptr ? blend->render_target_write_mask[0] : 0xF;
      if ((mask & 0xF) == 0x3 && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.sun_projection = true;
        ++g_known_sun_projections;
      } else if (vs != nullptr && ff7rt::ContainsName(vs->code, vs->code_size, "DrawRectangleParameters") &&
                 ps_has("LightAttenuationTexture") && ps_has("DeferredLightUniforms") &&
                 ps_has("SceneTexturesStruct_GBufferBTexture")) {
        const char* names[5] = {"SceneTexturesStruct_SceneDepthTexture", "SceneTexturesStruct_GBufferATexture",
                                "SceneTexturesStruct_GBufferBTexture", "View", "DeferredLightUniforms"};
        ff7rt::ResourceInfo infos[5];
        // Its View: every member (our pass, the scene's instances and the frame identity read it).
        std::string why = "a binding our pass reads is missing";
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 5, infos) &&
            ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewAllMembers, &why)) {
          info.sun_light = true;
          info.sun = {infos[0].binding, infos[1].binding, infos[2].binding, infos[3].binding, infos[4].binding};
          ++g_known_sun_lights;
        } else {
          ++g_sun_layouts_unknown;
          NoteLayout("The sun's light pipeline", why);
        }
      }
    }
  }
  if (info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none && !info.shadow_depth && !info.sun_projection &&
      !info.sun_light)
    return;
  if (info.shadow_depth) ++g_known_shadow_depth;
  if (info.draw != Draw::none) {
    info.layout = DrawLayoutOf(info.draw, count, subobjects);
    if (!info.layout.ok) ++g_draw_layouts_unknown;
  }
  if (info.pass != ff7rt::PassKind::kNone) ++g_known_passes[static_cast<int>(info.pass)];
  if (info.draw != Draw::none) ++g_known_draws[static_cast<int>(info.draw)];
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines[pipeline.handle] = info;
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines.erase(pipeline.handle);
}

// ---------------------------------------------------------------------------------------------
// Command lists: Direct3D 12 has one pipeline slot but separate graphics and compute root arguments, followed here per
// root parameter so the compute ones can be put back after our survey at a culling-chain dispatch.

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

void OnInitCommandList(command_list* cmd_list) {
  CommandListData* data = cmd_list->create_private_data<CommandListData>();
  auto* native = reinterpret_cast<ID3D12CommandList*>(cmd_list->get_native());
  const D3D12_COMMAND_LIST_TYPE type = native->GetType();
  data->usable = type == D3D12_COMMAND_LIST_TYPE_DIRECT || type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
}

void OnDestroyCommandList(command_list* cmd_list) {
  if (auto* data = cmd_list->get_private_data<CommandListData>()) g_manager.AtReset(&data->work);
  cmd_list->destroy_private_data<CommandListData>();
}

void OnResetCommandList(command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  g_manager.AtReset(&data->work);
  data->current = {};
  data->current_pipeline = 0;
  data->graphics = {};
  data->compute = {};
  data->dsv = 0;
  data->render_targets = 0;
  data->rtv_count = 0;
  data->in_render_pass = false;
  data->topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  data->attenuation = nullptr;
  data->attenuation_state = D3D12_RESOURCE_STATE_COMMON;
  data->view_address = data->view_key = 0;
  data->view_frame = 0xFFFFFFFFu;
  for (CommandListData::VertexBuffer& vb : data->vertex_buffers) vb = {};
  data->index_buffer = {};
}

void OnBindRenderTargetsAndDepthStencil(command_list* cmd_list, uint32_t count, const resource_view* rtvs,
                                        resource_view dsv) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  data->dsv = dsv.handle;
  data->render_targets = 0;
  for (uint32_t i = 0; i < count && rtvs != nullptr; ++i) data->render_targets += rtvs[i].handle != 0;
  data->rtv_count = rtvs != nullptr ? std::min<uint32_t>(count, 8) : 0;
  for (uint32_t i = 0; i < data->rtv_count; ++i) data->rtvs[i] = rtvs[i].handle;
}

void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  for (uint32_t i = 0; i < count; ++i)
    if (states[i] == dynamic_state::primitive_topology) data->topology = static_cast<D3D12_PRIMITIVE_TOPOLOGY>(values[i]);
}

void OnBindVertexBuffers(command_list* cmd_list, uint32_t first, uint32_t count, const resource* buffers,
                         const uint64_t* offsets, const uint32_t* strides) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || buffers == nullptr) return;
  for (uint32_t i = 0; i < count && first + i < 16; ++i)
    data->vertex_buffers[first + i] = {buffers[i].handle, offsets != nullptr ? offsets[i] : 0,
                                       strides != nullptr ? strides[i] : 0};
}

void OnBindIndexBuffer(command_list* cmd_list, resource buffer, uint64_t offset, uint32_t index_size) {
  if (auto* data = cmd_list->get_private_data<CommandListData>()) data->index_buffer = {buffer.handle, offset, index_size};
}

// The same through a Direct3D 12 render pass.
bool OnBeginRenderPass(command_list* cmd_list, uint32_t count, const render_pass_render_target_desc* rts,
                       const render_pass_depth_stencil_desc* ds, render_pass_flags) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  data->dsv = ds != nullptr ? ds->view.handle : 0;
  data->render_targets = 0;
  for (uint32_t i = 0; i < count && rts != nullptr; ++i) data->render_targets += rts[i].view.handle != 0;
  data->rtv_count = 0;
  data->in_render_pass = true;  // our sun pass cannot set render targets inside one
  return false;
}

bool OnEndRenderPass(command_list* cmd_list) {
  if (auto* data = cmd_list->get_private_data<CommandListData>()) data->in_render_pass = false;
  return false;
}

// A barrier on the scene depth after the base pass dispatch we took it from: its state is no longer the one the check
// relies on (the depth plane in DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE).
// ReShade's resource usage values are Direct3D 12's states (general: COMMON).
D3D12_RESOURCE_STATES StatesOf(resource_usage usage) {
  const uint32_t v = static_cast<uint32_t>(usage);
  return (v & 0x80000000u) != 0 ? D3D12_RESOURCE_STATE_COMMON : static_cast<D3D12_RESOURCE_STATES>(v);
}

// Also: the light attenuation texture's state after the game's barriers on it.
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage*,
               const resource_usage* new_states) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  for (uint32_t i = 0; i < count; ++i) {
    const auto* r = reinterpret_cast<ID3D12Resource*>(resources[i].handle);
    if (r == nullptr) continue;
    if (data->work.depth.depth != nullptr && r == data->work.depth.depth) data->work.depth_touched = true;
    if (r == data->attenuation && new_states != nullptr) data->attenuation_state = StatesOf(new_states[i]);
  }
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage, pipeline pipeline) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  data->current_pipeline = pipeline.handle;
  std::shared_lock lock(g_pipelines_mutex);
  const auto it = g_pipelines.find(pipeline.handle);
  data->current = it != g_pipelines.end() ? it->second : PipelineInfo{};
}

Bound& BoundFor(CommandListData& data, shader_stage stages) {
  return (stages & shader_stage::compute) != 0 ? data.compute : data.graphics;
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  Bound& bound = BoundFor(*data, stages);
  bound.Use(layout);
  if (bound.tables.size() < first + count) bound.tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) bound.tables[first + i] = tables[i];
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || update.count == 0 || update.descriptors == nullptr) return;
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
      break;
  }
}

void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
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

bool IsTable(pipeline_layout_param_type type) {
  return type == pipeline_layout_param_type::descriptor_table ||
         type == pipeline_layout_param_type::descriptor_table_with_flags;
}

// Whether the compute root arguments set in this command list can be put back after our pass. A table or root
// constants the game never set are undefined before our pass and stay undefined after it (the game sets them before a
// shader of its own reads them), so they need nothing. A root buffer that was not seen may have been set after all
// (ReShade reports one only when it can resolve its address), so an unseen root buffer blocks.
bool CanRestore(const ff7rt::Descriptors& descriptors, const Bound& bound, std::string* why,
                const char* stage = "compute") {
  if (bound.layout == 0) {
    *why = std::string("no ") + stage + " layout";
    return false;
  }
  const std::vector<pipeline_layout_param_type> types = descriptors.ParamTypes(bound.layout);
  if (types.empty()) {
    *why = std::string("unknown ") + stage + " layout";
    return false;
  }
  for (size_t i = 0; i < types.size(); ++i) {
    if (!IsTable(types[i]) && descriptors.IsSamplerParam(bound.layout, i)) continue;  // static samplers
    if (IsTable(types[i]) || types[i] == pipeline_layout_param_type::push_constants) continue;
    if (i >= bound.buffers.size() || bound.buffers[i].type == descriptor_type::sampler ||
        bound.buffers[i].range.buffer.handle == 0) {
      *why = std::string(stage) + " root buffer " + std::to_string(i) + " not seen (" +
             descriptors.Describe(bound.layout) + ")";
      return false;
    }
  }
  return true;
}

void RestoreCompute(ID3D12GraphicsCommandList* list, const Bound& bound) {
  list->SetComputeRootSignature(reinterpret_cast<ID3D12RootSignature*>(bound.layout.handle));
  for (UINT i = 0; i < bound.tables.size(); ++i)
    if (bound.tables[i] != 0) list->SetComputeRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{bound.tables[i].handle});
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

ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle) {
  descriptor_heap heap = {0};
  dev->get_descriptor_heap_offset(descriptor_table{gpu_handle}, 0, 0, &heap, nullptr);
  return reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle);
}

// The game's descriptors of this dispatch for each resource the kind reads, its constant buffers, and the heap the
// tables live in (all in one).
bool MakeBindings(device* dev, const ff7rt::Descriptors& descriptors, const Bound& bound, ff7rt::PassKind kind,
                  shader_stage stage, ff7rt::survey::GameBindings* game, ID3D12DescriptorHeap** heap,
                  std::string* why) {
  size_t count = 0;
  const ff7rt::PassResource* resources = ff7rt::PassResources(kind, &count);
  game->kind = kind;
  *heap = nullptr;
  for (size_t i = 0; i < count; ++i) {
    ff7rt::Descriptors::Slot slot;
    if (!descriptors.LocateShaderResource(bound.layout, bound.tables, resources[i].pixel ? shader_stage::pixel : stage,
                                          resources[i].reg, resources[i].space, &slot)) {
      *why = std::string(resources[i].name) + " is in no bound table (" + descriptors.Describe(bound.layout) + ")";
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
    if (!descriptors.LocateRootConstantBuffer(bound.layout, at, reg, 0, &param) || param >= bound.buffers.size() ||
        bound.buffers[param].type != descriptor_type::constant_buffer)
      return false;
    *address = Address(bound.buffers[param].range);
    return *address != 0;
  };
  if (!root_cbv(stage, 0, &game->globals)) {
    *why = "no $Globals at b0";
    return false;
  }
  if ((kind == ff7rt::PassKind::kBase || kind == ff7rt::PassKind::kMasked) && !root_cbv(stage, 2, &game->groups)) {
    *why = "no rendering groups at b2";
    return false;
  }
  if (kind == ff7rt::PassKind::kMasked && !root_cbv(shader_stage::pixel, 0, &game->pixel_globals)) {
    *why = "no pixel shader $Globals at b0";
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------------------------
// The environment passes

std::atomic<uint64_t> g_runs[ff7rt::kPassKinds];
std::atomic<uint64_t> g_draws[3];
std::atomic<uint64_t> g_restores{0};
std::atomic<uint64_t> g_skipped_restore{0};
std::atomic<uint64_t> g_skipped_bindings{0};
std::mutex g_skip_mutex;
std::string g_skip_why;

void NoteSkip(std::atomic<uint64_t>& counter, const std::string& why) {
  ++counter;
  std::lock_guard lock(g_skip_mutex);
  g_skip_why = why;
}

// Just before a culling-chain dispatch: our survey, then the game's compute state back for its dispatch.
void AtChainDispatch(command_list* cmd_list, CommandListData& data) {
  const ff7rt::PassKind kind = data.current.pass;
  ++g_runs[static_cast<int>(kind)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(kind)) return;
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  std::string why;
  if (!CanRestore(*descriptors, data.compute, &why)) {
    NoteSkip(g_skipped_restore, why);
    return;
  }
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  if (!MakeBindings(dev, *descriptors, data.compute, kind, shader_stage::compute, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (!g_manager.AtChainDispatch(list, &data.work, game)) return;
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  ++g_restores;
}

// The frame and view a View constant buffer belongs to (capture::ViewKey), into data.view_key and data.view_frame:
// its View_StateFrameIndex and View_PreViewTranslation (view_layout.h), read from the game's upload buffer, where
// single-frame uniform buffers live. Once per list and address (a list's draws share their View). Key 0 and frame ~0
// when the buffer is not CPU-readable.
std::atomic<uint64_t> g_view_frames_unread{0};
void ViewIdentityOf(CommandListData& data, const buffer_range& range) {
  const uint64_t address = Address(range);
  if (address == data.view_address) return;
  data.view_address = address;
  data.view_key = 0;
  data.view_frame = 0xFFFFFFFFu;
  auto* r = reinterpret_cast<ID3D12Resource*>(range.buffer.handle);
  D3D12_HEAP_PROPERTIES heap = {};
  D3D12_HEAP_FLAGS flags = {};
  bool readable = r != nullptr && SUCCEEDED(r->GetHeapProperties(&heap, &flags));
  readable = readable && (heap.Type == D3D12_HEAP_TYPE_UPLOAD || heap.Type == D3D12_HEAP_TYPE_READBACK ||
                          (heap.Type == D3D12_HEAP_TYPE_CUSTOM &&
                           heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                           heap.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_UNKNOWN));
  if (readable) {
    const D3D12_RESOURCE_DESC desc = r->GetDesc();
    readable = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
               range.offset + FF7RT_VIEW_STATE_FRAME_INDEX + 4 <= desc.Width;
  }
  void* p = nullptr;
  if (!readable || FAILED(r->Map(0, nullptr, &p)) || p == nullptr) {
    ++g_view_frames_unread;
    return;
  }
  const uint8_t* view = static_cast<const uint8_t*>(p) + range.offset;
  uint32_t frame = 0;
  float translation[3] = {};
  memcpy(&frame, view + FF7RT_VIEW_STATE_FRAME_INDEX, 4);
  memcpy(translation, view + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
  const D3D12_RANGE written = {0, 0};
  r->Unmap(0, &written);
  data.view_frame = frame;
  data.view_key = ff7rt::capture::ViewKey(frame, translation);
}

// A base pass dispatch: its bindings, for the survey at the list's close.
void AtBaseDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kBase)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kBase)) return;
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *descriptors, data.graphics, ff7rt::PassKind::kBase, shader_stage::mesh, &game, &heap, &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  // The scene depth and the View for the check: the depth plane is read through an SRV of the view's format.
  ff7rt::capture::DepthInfo depth;
  if (data.dsv != 0) {
    const resource r = dev->get_resource_from_view(resource_view{data.dsv});
    const auto format = static_cast<DXGI_FORMAT>(dev->get_resource_view_desc(resource_view{data.dsv}).format);
    const DXGI_FORMAT srv = format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS
                            : format == DXGI_FORMAT_D32_FLOAT         ? DXGI_FORMAT_R32_FLOAT
                            : format == DXGI_FORMAT_D24_UNORM_S8_UINT ? DXGI_FORMAT_R24_UNORM_X8_TYPELESS
                            : format == DXGI_FORMAT_D16_UNORM         ? DXGI_FORMAT_R16_UNORM
                                                                      : DXGI_FORMAT_UNKNOWN;
    uint32_t param = 0;
    if (r.handle != 0 && srv != DXGI_FORMAT_UNKNOWN &&
        descriptors->LocateRootConstantBuffer(data.graphics.layout, shader_stage::mesh, 1, 0, &param) &&
        param < data.graphics.buffers.size() && data.graphics.buffers[param].type == descriptor_type::constant_buffer) {
      depth.depth = reinterpret_cast<ID3D12Resource*>(r.handle);
      depth.srv_format = srv;
      depth.view = Address(data.graphics.buffers[param].range);
      depth.globals = game.globals;
      ViewIdentityOf(data, data.graphics.buffers[param].range);
      depth.view_key = data.view_key;
      depth.view_frame = data.view_frame;
    }
  }
  g_manager.AtBaseDispatch(&data.work, game, heap, depth);
}

// A masked prepass dispatch: its bindings, for the masks at the list's close.
void AtMaskedDispatch(command_list* cmd_list, CommandListData& data) {
  ++g_runs[static_cast<int>(ff7rt::PassKind::kMasked)];
  if (!g_manager_ready || !data.usable || !g_manager.Wants(ff7rt::PassKind::kMasked)) return;
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  ff7rt::survey::GameBindings game;
  ID3D12DescriptorHeap* heap = nullptr;
  std::string why;
  if (!MakeBindings(dev, *descriptors, data.graphics, ff7rt::PassKind::kMasked, shader_stage::mesh, &game, &heap,
                    &why)) {
    NoteSkip(g_skipped_bindings, why);
    return;
  }
  g_manager.AtMaskedDispatch(&data.work, game, heap);
}

bool IsChain(ff7rt::PassKind kind) {
  return kind == ff7rt::PassKind::kCulling || kind == ff7rt::PassKind::kLod || kind == ff7rt::PassKind::kMeshlet;
}

bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || !IsChain(data->current.pass)) return false;
  const Timer timer(kCbChain);
  AtChainDispatch(cmd_list, *data);
  return false;
}

bool OnDispatchMesh(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.pass == ff7rt::PassKind::kBase) {
    const Timer timer(kCbEnvironment);
    AtBaseDispatch(cmd_list, *data);
  } else if (data->current.pass == ff7rt::PassKind::kMasked) {
    const Timer timer(kCbEnvironment);
    AtMaskedDispatch(cmd_list, *data);
  }
  return false;
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  const Timer timer(kCbEnvironment);
  const ff7rt::PassKind kind = data->current.pass;
  if (IsChain(kind) && (type == indirect_command::dispatch || type == indirect_command::unknown))
    AtChainDispatch(cmd_list, *data);
  else if (kind == ff7rt::PassKind::kBase &&
           (type == indirect_command::dispatch_mesh || type == indirect_command::unknown))
    AtBaseDispatch(cmd_list, *data);
  else if (kind == ff7rt::PassKind::kMasked &&
           (type == indirect_command::dispatch_mesh || type == indirect_command::unknown))
    AtMaskedDispatch(cmd_list, *data);
  return false;
}

std::atomic<uint64_t> g_draws_recorded{0};
std::atomic<uint64_t> g_draws_skipped{0};
std::atomic<uint64_t> g_draws_not_casting{0};  // recorded draws whose section no shadow pass draws

// What casts the game's shadows (docs/recon.md, "What casts the game's shadows"): the sections (index buffer, first
// index, index count) its shadow depth passes draw. A base pass section none of them drew stays out of our sun's
// rays, as the game leaves it out of its shadow maps (faces, eyes, lashes, its lamp posts). Kept for the session:
// a frame's shadow passes may be recorded after its base pass, on other threads.
std::mutex g_casters_mutex;
constexpr uint8_t kCastsBit = 1, kMaskedBit = 2;  // a section's flags: drawn into a shadow map, cut out there by a mask
std::unordered_map<uint64_t, uint8_t> g_casters;
std::atomic<uint64_t> g_caster_draws{0};
std::atomic<uint64_t> g_draws_masked{0};  // recorded draws given their mask

uint64_t SectionKey(uint64_t index_buffer, uint64_t first_byte, uint32_t index_count) {
  uint64_t h = index_buffer * 0x9E3779B97F4A7C15ull;
  h ^= first_byte + 0x632BE59BD9B4E019ull + (h << 6) + (h >> 2);
  h ^= uint64_t{index_count} + 0x85EBCA77C2B2AE63ull + (h << 6) + (h >> 2);
  return h;
}

void NoteCaster(const CommandListData& data, uint32_t first_index, uint32_t index_count) {
  const CommandListData::VertexBuffer& ib = data.index_buffer;
  if (ib.buffer == 0) return;
  const uint64_t key = SectionKey(ib.buffer, ib.offset + uint64_t{first_index} * ib.stride, index_count);
  ++g_caster_draws;
  std::lock_guard lock(g_casters_mutex);
  g_casters[key] |= kCastsBit | (data.current.shadow_masked ? kMaskedBit : 0);
}

// A section's flags; before the first shadow pass everything casts.
uint8_t CasterFlags(uint64_t key) {
  std::lock_guard lock(g_casters_mutex);
  if (g_casters.empty()) return kCastsBit;
  const auto it = g_casters.find(key);
  return it != g_casters.end() ? it->second : 0;
}
std::mutex g_draw_skip_mutex;
std::string g_draw_skip_why;

void SkipDraw(const char* why) {
  ++g_draws_skipped;
  std::lock_guard lock(g_draw_skip_mutex);
  g_draw_skip_why = why;
}

// A skinned or GPU scene draw of the base pass in the frame a check samples: what our passes need, all of it checked
// against the buffers' sizes (our root views have no bounds checks).
void RecordDraw(command_list* cmd_list, CommandListData& data, uint32_t index_count, uint32_t instance_count,
                uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) {
  const Timer timer(kCbDraw);
  const DrawLayout& l = data.current.layout;
  if (!l.ok) return SkipDraw("its pipeline's inputs are not the known ones");
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  const auto size_of = [&](uint64_t buffer) {
    return buffer != 0 ? dev->get_resource_desc(resource{buffer}).buffer.size : 0;
  };
  const auto address = [](uint64_t buffer, uint64_t offset) {
    return reinterpret_cast<ID3D12Resource*>(buffer)->GetGPUVirtualAddress() + offset;
  };
  ff7rt::capture::DrawRecord r;
  r.skinned = data.current.draw == Draw::skinned;
  ff7rt::draws::Geometry& g = r.geometry;
  // Positions: float3, a stream of their own.
  const CommandListData::VertexBuffer& pos = data.vertex_buffers[l.pos_slot];
  const uint64_t pos_size = size_of(pos.buffer);
  if (pos.buffer == 0 || pos.stride != 12 || pos.offset % 4 != 0 || pos.offset >= pos_size)
    return SkipDraw("no float3 position stream");
  g.positions = address(pos.buffer, pos.offset);
  g.vertex_count = static_cast<uint32_t>(std::min<uint64_t>((pos_size - pos.offset) / 12, 0xFFFFFFFFu));
  // Indices: 16 or 32 bits, from a 4-byte aligned address.
  const CommandListData::VertexBuffer& ib = data.index_buffer;
  const uint64_t ib_size = size_of(ib.buffer), first = ib.offset + uint64_t{first_index} * ib.stride;
  if (ib.buffer == 0 || (ib.stride != 2 && ib.stride != 4) || first + uint64_t{index_count} * ib.stride > ib_size ||
      ib_size - (first & ~uint64_t{3}) > 0xFFFFFFFFu)
    return SkipDraw("no index buffer in range");
  r.section = SectionKey(ib.buffer, first, index_count);
  const uint8_t caster = CasterFlags(r.section);
  r.casts = (caster & kCastsBit) != 0;
  g.indices = address(ib.buffer, first & ~uint64_t{3});
  g.index_byte_offset = static_cast<uint32_t>(first & 3);
  g.index_bytes = static_cast<uint32_t>(ib_size - (first & ~uint64_t{3}));
  g.index_count = index_count;
  g.index_size = ib.stride;
  g.base_vertex = vertex_offset;
  ff7rt::Descriptors::Slot slot;
  if (!descriptors->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::vertex, l.srv.reg,
                                         l.srv.space, &slot) ||
      slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
    return SkipDraw("its BoneMatrices or GPU scene is in no bound table");
  const D3D12_GPU_DESCRIPTOR_HANDLE srv = {data.graphics.tables[slot.param].handle +
                                           uint64_t{slot.binding} * g_srv_increment};
  r.heap = HeapOf(dev, srv.ptr);
  if (r.heap == nullptr) return SkipDraw("its descriptor is in no known heap");
  const auto root_range = [&](const ff7rt::Binding& b) -> const buffer_range* {
    uint32_t param = 0;
    if (!descriptors->LocateRootConstantBuffer(data.graphics.layout, shader_stage::vertex, b.reg, b.space, &param) ||
        param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
      return nullptr;
    return &data.graphics.buffers[param].range;
  };
  const auto root_cbv = [&](const ff7rt::Binding& b) -> D3D12_GPU_VIRTUAL_ADDRESS {
    const buffer_range* range = root_range(b);
    return range != nullptr ? Address(*range) : 0;
  };
  const buffer_range* view = root_range(l.view);
  r.view = view != nullptr ? Address(*view) : 0;
  if (r.view == 0) return SkipDraw("no View constant buffer");
  ViewIdentityOf(data, *view);
  r.view_key = data.view_key;
  r.view_frame = data.view_frame;
  if (r.skinned) {
    const CommandListData::VertexBuffer& skin = data.vertex_buffers[l.skin_slot];
    const uint64_t skin_size = size_of(skin.buffer);
    if (skin.buffer == 0 || skin.stride == 0 || skin.stride % 4 != 0 || skin.offset % 4 != 0 ||
        skin.offset >= skin_size || skin_size - skin.offset > 0xFFFFFFFFu)
      return SkipDraw("no skin stream");
    g.skin = address(skin.buffer, skin.offset);
    g.skin_stride = skin.stride;
    g.skin_bytes = static_cast<uint32_t>(skin_size - skin.offset);
    g.index_at = l.index_at;
    g.weight_at = l.weight_at;
    g.extra_index_at = l.extra_index_at;
    g.extra_weight_at = l.extra_weight_at;
    g.bones = srv;
    r.primitive = root_cbv(l.primitive);
    if (r.primitive == 0) return SkipDraw("no Primitive constant buffer");
  } else {
    const CommandListData::VertexBuffer& ids = data.vertex_buffers[l.id_slot];
    const uint64_t ids_size = size_of(ids.buffer),
                   at = ids.offset + uint64_t{first_instance} * ids.stride + l.id_offset;
    if (ids.buffer == 0 || ids.stride < 4 || at % 4 != 0 || instance_count == 0 ||
        at + uint64_t{instance_count - 1} * ids.stride + 4 > ids_size || ids_size - at > 0xFFFFFFFFu)
      return SkipDraw("no primitive ID stream in range");
    r.ids = address(ids.buffer, at);
    r.id_stride = ids.stride;
    r.id_bytes = static_cast<uint32_t>(ids_size - at);
    r.instance_count = instance_count;
    r.scene = srv;
  }
  // A section the game's shadow pass cuts out by its mask: the base pass's descriptor of the mask and its UVs.
  if ((caster & kMaskedBit) != 0 && l.uv_slot != 0xFF && l.mask.reg != 0xFF) {
    const CommandListData::VertexBuffer& uv = data.vertex_buffers[l.uv_slot];
    const uint64_t uv_size = size_of(uv.buffer), uv_from = uv.offset + l.uv_at;
    ff7rt::Descriptors::Slot mask_slot;
    if (uv.buffer != 0 && uv.stride >= 4 && uv_from % 4 == 0 && uv_from + 4 <= uv_size &&
        descriptors->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel,
                                          l.mask.reg, l.mask.space, &mask_slot) &&
        mask_slot.param < data.graphics.tables.size() && data.graphics.tables[mask_slot.param].handle != 0) {
      r.mask = {data.graphics.tables[mask_slot.param].handle + uint64_t{mask_slot.binding} * g_srv_increment};
      if (HeapOf(dev, r.mask.ptr) == r.heap) {
        g.uvs = address(uv.buffer, uv_from);
        g.uv_stride = uv.stride;
        g.uv_bytes = static_cast<uint32_t>(std::min<uint64_t>(uv_size - uv_from, 0xFFFFFFFFu));
        r.masked = true;
      }
    }
  }
  g_manager.AtDraw(&data.work, r);
  ++g_draws_recorded;
  if (!r.casts) ++g_draws_not_casting;
  if (r.masked) ++g_draws_masked;
}

// ---------------------------------------------------------------------------------------------
// Stage 2: the sun's shadows

std::atomic<uint64_t> g_sun_projection_draws{0}, g_sun_draws{0}, g_sun_passes{0}, g_sun_skipped{0};
std::mutex g_sun_skip_mutex;
std::string g_sun_skip_why;

void SkipSun(const std::string& why) {
  ++g_sun_skipped;
  std::lock_guard lock(g_sun_skip_mutex);
  g_sun_skip_why = why;
}

// A sun shadow projection draw: its render target is the light attenuation texture (B8G8R8A8 in Kalm; any single-sample
// 2D format is taken, in case another add-on such as RenoDX upgraded it: the pass makes a pipeline per format), in
// RENDER_TARGET now.
void NoteAttenuation(command_list* cmd_list, CommandListData& data) {
  ++g_sun_projection_draws;
  if (data.rtv_count == 0 || data.rtvs[0] == 0) return;
  device* dev = cmd_list->get_device();
  const resource r = dev->get_resource_from_view(resource_view{data.rtvs[0]});
  if (r.handle == 0) return;
  auto* texture = reinterpret_cast<ID3D12Resource*>(r.handle);
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
      desc.DepthOrArraySize != 1)
    return;
  data.attenuation = texture;
  data.attenuation_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
}

// The sun's light draw: its view's TLAS, then our visibility into the light attenuation texture, then the game's
// state back for its draw.
void AtSunDraw(command_list* cmd_list, CommandListData& data) {
  ++g_sun_draws;
  if (!g_sun_enabled || !g_sun_ready || !g_manager_ready || !data.usable) return;
  const Timer timer(kCbSun);
  if (data.attenuation == nullptr) return SkipSun("no sun shadow projection before it in its command list");
  if (data.in_render_pass) return SkipSun("drawn inside a render pass");
  if (data.rtv_count == 0) return SkipSun("no render targets known");
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  std::string why;
  if (!CanRestore(*descriptors, data.graphics, &why, "graphics")) return SkipSun(why);
  const SunLayout& l = data.current.sun;
  // The game's descriptors of the scene depth and G-buffers A and B in its pixel shader's table.
  const auto table_entry = [&](const ff7rt::Binding& b, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
    ff7rt::Descriptors::Slot slot;
    if (!descriptors->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel, b.reg,
                                           b.space, &slot) ||
        slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
      return false;
    handle->ptr = data.graphics.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
    return true;
  };
  const auto root_range = [&](const ff7rt::Binding& b) -> const buffer_range* {
    uint32_t param = 0;
    if (!descriptors->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, b.reg, b.space, &param) ||
        param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
      return nullptr;
    return &data.graphics.buffers[param].range;
  };
  ff7rt::sun::Inputs in;
  if (!table_entry(l.depth, &in.depth) || !table_entry(l.gbuffer_a, &in.gbuffer_a) ||
      !table_entry(l.gbuffer_b, &in.gbuffer_b))
    return SkipSun("the scene depth or G-buffers are in no bound table (" + descriptors->Describe(data.graphics.layout) +
                   ")");
  const buffer_range* view = root_range(l.view);
  const buffer_range* light = root_range(l.light);
  in.view = view != nullptr ? Address(*view) : 0;
  in.light = light != nullptr ? Address(*light) : 0;
  if (in.view == 0 || in.light == 0) return SkipSun("no View or DeferredLightUniforms constant buffer");
  ViewIdentityOf(data, *view);  // the view whose scene the rays trace
  const uint64_t view_key = data.view_key;
  in.attenuation = data.attenuation;
  in.attenuation_state = data.attenuation_state;
  in.normal_bias = g_normal_bias;
  in.normal_scale = g_normal_scale;
  in.light_bias = g_light_bias;
  in.hair_bias = g_hair_bias;
  // The game's state as it set it in this list.
  ff7rt::sun::GameState game;
  game.root_signature = reinterpret_cast<ID3D12RootSignature*>(data.graphics.layout.handle);
  const size_t params = std::max({data.graphics.tables.size(), data.graphics.buffers.size(),
                                  data.graphics.constants.size()});
  game.args.resize(params);
  for (size_t i = 0; i < params; ++i) {
    ff7rt::sun::GameState::RootArg& a = game.args[i];
    if (i < data.graphics.tables.size() && data.graphics.tables[i].handle != 0) {
      a.kind = ff7rt::sun::GameState::RootArg::Kind::kTable;
      a.value = data.graphics.tables[i].handle;
    } else if (i < data.graphics.buffers.size() && Address(data.graphics.buffers[i].range) != 0) {
      const descriptor_type type = data.graphics.buffers[i].type;
      a.kind = type == descriptor_type::constant_buffer               ? ff7rt::sun::GameState::RootArg::Kind::kCbv
               : type == descriptor_type::buffer_shader_resource_view ? ff7rt::sun::GameState::RootArg::Kind::kSrv
               : type == descriptor_type::buffer_unordered_access_view ? ff7rt::sun::GameState::RootArg::Kind::kUav
                                                                       : ff7rt::sun::GameState::RootArg::Kind::kNone;
      a.value = Address(data.graphics.buffers[i].range);
    } else if (i < data.graphics.constants.size() && !data.graphics.constants[i].empty()) {
      a.kind = ff7rt::sun::GameState::RootArg::Kind::kConstants;
      a.constants = data.graphics.constants[i];
    }
  }
  game.pipeline = reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline);
  game.topology = data.topology;
  game.render_target_count = data.rtv_count;
  for (uint32_t i = 0; i < data.rtv_count; ++i) game.render_targets[i].ptr = static_cast<SIZE_T>(data.rtvs[i]);
  game.depth_stencil.ptr = static_cast<SIZE_T>(data.dsv);
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  // The view's scene is built here (a compute pass and the TLAS, at its first sun's draw): the game's compute state,
  // when it set one in this list, goes back after it (none before the sun's draw in Kalm's lighting list).
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*descriptors, data.compute, &why)) return SkipSun(why);
  ff7rt::capture::Manager::SceneView scene;
  if (!g_manager.AtSunDraw(list, &data.work, in.view, view_key, &scene, &why)) return SkipSun(why);
  if (compute_set) RestoreCompute(list, data.compute);
  in.tlas = scene.tlas;
  in.records = scene.records;
  in.uv_soup = scene.uv_soup;
  in.masks = scene.masks;
  bool recorded = false;
  {
    std::lock_guard lock(g_sun_mutex);
    recorded = g_sun_pass.Record(list, in, game, &why);
  }
  g_manager.AtSunPassDone(list, &data.work);
  if (recorded) {
    ++g_sun_passes;
  } else {
    if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);  // the scene's compute pass changed it
    SkipSun(why);
  }
}

bool OnDraw(command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.sun_projection)
    NoteAttenuation(cmd_list, *data);
  else if (data->current.sun_light)
    AtSunDraw(cmd_list, *data);
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if (data->current.sun_projection) {
    NoteAttenuation(cmd_list, *data);
    return false;
  }
  if (data->current.sun_light) {
    AtSunDraw(cmd_list, *data);
    return false;
  }
  if (data->current.shadow_depth) NoteCaster(*data, first_index, index_count);
  if (data->current.draw == Draw::none) return false;
  ++g_draws[static_cast<int>(data->current.draw)];
  // The base pass draws into the G-buffer (seven targets); prepass, shadow and velocity draws bind at most one.
  if (g_manager_ready && data->usable && data->render_targets >= 4 && g_manager.WantsDraws())
    RecordDraw(cmd_list, *data, index_count, instance_count, first_index, vertex_offset, first_instance);
  return false;
}

// Just before the game closes the command list: the base pass surveys, cuts and readback copies. Nothing of the
// game's follows in this list, so nothing needs putting back.
void OnCloseCommandList(command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  // Lists with our work: readbacks, base pass or masked prepass dispatches (the masked prepass runs in lists of its
  // own, with no base pass), or the check frame's draws.
  if (data == nullptr || !data->usable ||
      (data->work.records.empty() && data->work.bases.empty() && data->work.masked.empty() &&
       data->work.draws.empty()))
    return;
  const Timer timer(kCbClose);
  g_manager.AtClose(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()), &data->work);
}

void OnExecuteCommandList(command_queue* queue, command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || !data->work.HasWork()) return;
  const Timer timer(kCbSubmit);
  g_manager.AtExecute(reinterpret_cast<ID3D12CommandQueue*>(queue->get_native()), &data->work);
}

// ---------------------------------------------------------------------------------------------
// Device

IDXGIAdapter3* g_adapter = nullptr;

void OnInitDevice(device* dev) {
  if (dev->get_api() != device_api::d3d12) return;
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  std::string text;
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    text += "ray tracing tier " + std::to_string(options5.RaytracingTier / 10) + "." +
            std::to_string(options5.RaytracingTier % 10);
  g_srv_increment = native->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (g_adapter == nullptr) {
    wchar_t system_dir[MAX_PATH];
    GetSystemDirectoryW(system_dir, MAX_PATH);
    if (HMODULE dxgi = LoadLibraryW((fs::path(system_dir) / L"dxgi.dll").c_str())) {
      using CreateFactory = HRESULT(WINAPI*)(UINT, REFIID, void**);
      auto create = reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory2"));
      IDXGIFactory4* factory = nullptr;
      if (create != nullptr && SUCCEEDED(create(0, IID_PPV_ARGS(&factory)))) {
        factory->EnumAdapterByLuid(native->GetAdapterLuid(), IID_PPV_ARGS(&g_adapter));
        factory->Release();
      }
    }
  }
  if (g_capture_enabled && !g_manager_ready) {
    std::string error;
    if (g_manager.Initialize(native, g_settings, &error)) {
      g_manager_ready = true;
      g_manager.SetSceneOn(g_sun_enabled);
      if (g_settings.frame_scene) {
        std::string sun_error;
        std::lock_guard lock(g_sun_mutex);
        if (g_sun_pass.Initialize(native, &sun_error))
          g_sun_ready = true;
        else
          text += "; sun pass not available: " + sun_error;
      }
      text += "; capture ready (copies " + std::to_string(g_settings.copies_mb) + " MB, soup " +
              std::to_string(g_settings.soup_mb) + " MB and its UVs " + std::to_string(g_settings.soup_mb / 3) +
              " MB, BLASes " + std::to_string(g_settings.blas_mb) + " MB)";
    } else {
      text += "; capture not available: " + error;
    }
  }
  Log(reshade::log::level::info, "Device: " + text + ".");
}

void OnDestroyDevice(device*) {
  g_manager_ready = false;
  g_sun_ready = false;
  {
    std::lock_guard lock(g_sun_mutex);
    g_sun_pass.Shutdown();
  }
  g_manager.Shutdown();
  ff7rt::survey::Shutdown();
}

std::string VideoMemory() {
  if (g_adapter == nullptr) return "video memory unknown";
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (FAILED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return "video memory unknown";
  char text[128];
  snprintf(text, sizeof(text), "video memory: budget %llu MB, in use %llu MB",
           static_cast<unsigned long long>(info.Budget >> 20), static_cast<unsigned long long>(info.CurrentUsage >> 20));
  return text;
}

// ---------------------------------------------------------------------------------------------
// Present: the capture's fences and readbacks; the log lines once per window

// A key counts only while the game's window is in front and neither Alt nor Ctrl is held (Alt+F4 closes the game).
bool KeyPressed(int vk, bool& was_down) {
  if (vk == 0) return false;
  const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
  const bool pressed = down && !was_down;
  was_down = down;
  if (!pressed || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0)
    return false;
  DWORD process = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &process);
  return process == GetCurrentProcessId();
}

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  // The key first: the manager plans the next frame's work at the present.
  static bool sun_key_down = false;
  if (KeyPressed(g_sun_key, sun_key_down)) {
    g_sun_enabled = !g_sun_enabled;
    g_manager.SetSceneOn(g_sun_enabled);
    Log(reshade::log::level::info, g_sun_enabled ? "Sun shadows: ours (ray traced)." : "Sun shadows: the game's.");
  }
  {
    const Timer timer(kCbPresent);
    if (g_manager_ready) g_manager.AtPresent();
  }
  static uint64_t window_start = Now();
  static uint64_t frames = 0, last_frames = 0;
  static uint64_t last_runs[ff7rt::kPassKinds] = {}, last_draws[3] = {};
  static uint64_t last_callback_ticks = 0, last_restores = 0, last_skip_restore = 0, last_skip_bindings = 0;
  static uint64_t last_kind_ticks[kCbKinds] = {};
  static const double frequency = Frequency();
  ++frames;
  const uint64_t now = Now();
  const double seconds = (now - window_start) / frequency;
  if (seconds < g_log_seconds) return;
  const double n = static_cast<double>(frames - last_frames);
  char line[768];
  std::string text;
  snprintf(line, sizeof(line), "%.0f frames in %.1f s. Per frame:", n, seconds);
  text = line;
  for (int k = 1; k < ff7rt::kPassKinds; ++k) {
    const uint64_t runs = g_runs[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", ff7rt::PassName(static_cast<ff7rt::PassKind>(k)),
             (runs - last_runs[k]) / n, g_known_passes[k].load());
    text += line;
    last_runs[k] = runs;
  }
  const char* draw_names[] = {"", "skinned", "GPU scene"};
  for (int d = 1; d < 3; ++d) {
    const uint64_t draws = g_draws[d].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", draw_names[d], (draws - last_draws[d]) / n, g_known_draws[d].load());
    text += line;
    last_draws[d] = draws;
  }
  uint64_t ticks = 0, kind_ticks[kCbKinds];
  for (int k = 0; k < kCbKinds; ++k) ticks += kind_ticks[k] = g_callback_ticks[k].load();
  const auto us = [&](int k) { return 1e6 * (kind_ticks[k] - last_kind_ticks[k]) / frequency / n; };
  snprintf(line, sizeof(line),
           ". This add-on's callbacks: %.1f us a frame (pipelines %.1f, culling chains %.1f, base pass and masked "
           "prepass %.1f, character and prop draws %.1f, the sun's draw %.1f, list closes %.1f, submissions %.1f, "
           "presents %.1f). ",
           1e6 * (ticks - last_callback_ticks) / frequency / n, us(kCbPipeline), us(kCbChain), us(kCbEnvironment),
           us(kCbDraw), us(kCbSun), us(kCbClose), us(kCbSubmit), us(kCbPresent));
  for (int k = 0; k < kCbKinds; ++k) last_kind_ticks[k] = kind_ticks[k];
  text += line;
  text += VideoMemory() + ".";
  Log(reshade::log::level::info, text);
  if (g_manager_ready) {
    std::string skip_why;
    {
      std::lock_guard lock(g_skip_mutex);
      skip_why = g_skip_why;
    }
    snprintf(line, sizeof(line),
             "Chain surveys with the game's state put back: %llu; skipped, state not restorable: %llu, bindings not "
             "found: %llu%s%s. Pipelines with an environment pass's names but other declarations: %u",
             static_cast<unsigned long long>(g_restores.load() - last_restores),
             static_cast<unsigned long long>(g_skipped_restore.load() - last_skip_restore),
             static_cast<unsigned long long>(g_skipped_bindings.load() - last_skip_bindings),
             skip_why.empty() ? "" : " (last: ", skip_why.empty() ? "" : (skip_why + ")").c_str(), g_unmatched.load());
    text = line;
    {
      std::lock_guard lock(g_unmatched_mutex);
      if (!g_unmatched_why.empty()) text += " (last: " + g_unmatched_why + ")";
    }
    Log(reshade::log::level::info, text + ".");
    {
      static uint64_t last_recorded = 0, last_skipped = 0, last_not_casting = 0, last_caster_draws = 0,
                      last_masked = 0;
      std::string draw_why;
      {
        std::lock_guard lock(g_draw_skip_mutex);
        draw_why = g_draw_skip_why;
      }
      const uint64_t recorded = g_draws_recorded.load(), skipped = g_draws_skipped.load(),
                     not_casting = g_draws_not_casting.load(), caster_draws = g_caster_draws.load(),
                     masked = g_draws_masked.load();
      size_t casters = 0;
      {
        std::lock_guard lock(g_casters_mutex);
        casters = g_casters.size();
      }
      snprintf(line, sizeof(line),
               "Character and prop draws recorded for the check: %llu (casting no shadow in the game: %llu, with "
               "their mask: %llu); skipped "
               "%llu%s%s. Skinned and GPU scene pipelines whose inputs are not the known ones: %u. Shadow depth "
               "draws %llu, pipelines %u; sections that cast %zu.",
               static_cast<unsigned long long>(recorded - last_recorded),
               static_cast<unsigned long long>(not_casting - last_not_casting),
               static_cast<unsigned long long>(masked - last_masked),
               static_cast<unsigned long long>(skipped - last_skipped), draw_why.empty() ? "" : " (last: ",
               draw_why.empty() ? "" : (draw_why + ")").c_str(), g_draw_layouts_unknown.load(),
               static_cast<unsigned long long>(caster_draws - last_caster_draws), g_known_shadow_depth.load(),
               casters);
      Log(reshade::log::level::info, line);
      last_recorded = recorded;
      last_skipped = skipped;
      last_not_casting = not_casting;
      last_caster_draws = caster_draws;
      last_masked = masked;
    }
    {
      static uint64_t last_projections = 0, last_sun_draws = 0, last_passes = 0, last_skipped = 0;
      std::string sun_why;
      {
        std::lock_guard lock(g_sun_skip_mutex);
        sun_why = g_sun_skip_why;
      }
      const uint64_t projections = g_sun_projection_draws.load(), sun_draws = g_sun_draws.load(),
                     passes = g_sun_passes.load(), skipped = g_sun_skipped.load();
      snprintf(line, sizeof(line),
               "Sun shadows %s: sun draws %llu, our passes %llu, skipped %llu%s%s; shadow projection draws %llu. "
               "Pipelines: sun light %u, sun projections %u, sun light layouts not understood %u. Views whose frame "
               "index could not be read %llu.",
               !g_sun_ready ? "not available" : g_sun_enabled ? "ours" : "the game's",
               static_cast<unsigned long long>(sun_draws - last_sun_draws),
               static_cast<unsigned long long>(passes - last_passes),
               static_cast<unsigned long long>(skipped - last_skipped), sun_why.empty() ? "" : " (last: ",
               sun_why.empty() ? "" : (sun_why + ")").c_str(),
               static_cast<unsigned long long>(projections - last_projections), g_known_sun_lights.load(),
               g_known_sun_projections.load(), g_sun_layouts_unknown.load(),
               static_cast<unsigned long long>(g_view_frames_unread.load()));
      Log(reshade::log::level::info, line);
      last_projections = projections;
      last_sun_draws = sun_draws;
      last_passes = passes;
      last_skipped = skipped;
    }
    for (const std::string& report : g_manager.Report()) Log(reshade::log::level::info, report);
    // The check's distances, for an image (tools/check_image.py), when a dump folder is set.
    static int dump_number = 0;
    for (const ff7rt::capture::CheckResult& c : g_manager.TakeChecks()) {
      if (g_dump_folder.empty() || c.image.empty()) continue;
      std::error_code ec;
      fs::create_directories(g_dump_folder, ec);
      const fs::path file = g_dump_folder / ("check_" + std::to_string(++dump_number) + ".bin");
      FILE* f = nullptr;
      if (_wfopen_s(&f, file.c_str(), L"wb") == 0 && f != nullptr) {
        const uint32_t header[2] = {c.samples_x, c.samples_y};
        fwrite(header, sizeof(header), 1, f);
        fwrite(c.image.data(), 4, c.image.size(), f);
        fclose(f);
        Log(reshade::log::level::info, "Check image written: " + file.string());
      }
    }
    g_manager.RequestCheck();  // one per window
    last_restores = g_restores.load();
    last_skip_restore = g_skipped_restore.load();
    last_skip_bindings = g_skipped_bindings.load();
  }
  window_start = now;
  last_frames = frames;
  last_callback_ticks = ticks;
}

void Initialize(HMODULE module) {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(module, path, MAX_PATH);
  const fs::path dir = fs::path(path).parent_path();
  g_ini_path = dir / "FF7RebirthRayTracing.ini";
  g_log_seconds = std::max(1, ReadIniInt(L"LogSeconds", 10));
  g_capture_enabled = ReadIniInt(L"Capture", 1) != 0;
  g_settings.copies_mb = static_cast<uint32_t>(std::clamp(ReadIniInt(L"CopiesMB", 256), 16, 2048));
  g_settings.work_mb = static_cast<uint32_t>(std::clamp(ReadIniInt(L"WorkMB", 256), 16, 2048));
  g_settings.soup_mb = static_cast<uint32_t>(std::clamp(ReadIniInt(L"SoupMB", 512), 16, 4000));
  g_settings.blas_mb = static_cast<uint32_t>(std::clamp(ReadIniInt(L"BlasMB", 1024), 16, 4000));
  g_settings.scratch_mb = static_cast<uint32_t>(std::clamp(ReadIniInt(L"ScratchMB", 256), 16, 2048));
  g_settings.check_step = static_cast<uint32_t>(std::clamp(ReadIniInt(L"CheckStep", 4), 1, 64));
  {
    wchar_t folder[MAX_PATH] = {};
    GetPrivateProfileStringW(L"FF7RebirthRayTracing", L"DumpFolder", L"", folder, MAX_PATH, g_ini_path.c_str());
    g_dump_folder = folder;
    g_settings.check_image = !g_dump_folder.empty();
  }
  g_settings.survey_every = static_cast<uint32_t>(std::clamp(ReadIniInt(L"SurveyEvery", 60), 1, 600));
  g_settings.rebuild_frames = static_cast<uint32_t>(std::clamp(ReadIniInt(L"RebuildFrames", 300), 0, 100000));
  g_settings.max_rebuilding = static_cast<uint32_t>(std::clamp(ReadIniInt(L"MaxRebuilding", 2), 1, 64));
  g_settings.stuck_frames = static_cast<uint32_t>(std::clamp(ReadIniInt(L"StuckFrames", 300), 10, 100000));
  g_settings.blas_builds_per_frame = static_cast<uint32_t>(std::clamp(ReadIniInt(L"BlasBuildsPerFrame", 64), 1, 100000));
  g_settings.blas_triangles_per_frame =
      static_cast<uint32_t>(std::clamp(ReadIniInt(L"BlasTrianglesPerFrame", 1 << 19), 1024, 1 << 28));
  g_settings.mask_slots = static_cast<uint32_t>(std::clamp(ReadIniInt(L"MaskSlots", 1024), 64, 4096));
  // Stage 2: the scene every frame and our sun shadows.
  g_settings.frame_scene = ReadIniInt(L"SunShadows", 1) != 0;
  g_settings.character_rebuild_frames =
      static_cast<uint32_t>(std::clamp(ReadIniInt(L"CharacterRebuildFrames", 64), 1, 100000));
  g_sun_enabled = g_settings.frame_scene;
  g_sun_key = std::clamp(ReadIniInt(L"SunShadowsKey", VK_DELETE), 0, 255);
  g_normal_bias = std::clamp(ReadIniFloat(L"NormalBias", 2.0f), 0.0f, 50.0f);
  g_normal_scale = std::clamp(ReadIniFloat(L"NormalScale", 0.002f), 0.0f, 0.1f);
  g_light_bias = std::clamp(ReadIniFloat(L"LightBias", 1.0f), 0.0f, 50.0f);
  g_hair_bias = std::clamp(ReadIniFloat(L"HairBias", 8.0f), 0.0f, 100.0f);
  // NPC Motion and the Vegetation and Hair Fix ship dxcompiler.dll in their folders.
  const fs::path dll_dirs[] = {dir / "FF7RebirthRayTracing", dir / "FF7RebirthNpcMotion",
                               dir / "FF7RebirthVegetationAndHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error)) {
    char sun[160];
    snprintf(sun, sizeof(sun), "sun shadows %s (key %d), biases normal %.2f cm + %.4f/cm, light %.2f cm, hair %.2f cm",
             g_settings.frame_scene ? "on" : "off", g_sun_key, g_normal_bias, g_normal_scale, g_light_bias,
             g_hair_bias);
    Log(reshade::log::level::info, std::string("Stage 2 build 1 loaded; ") + sun + "; capture " +
                                       (g_capture_enabled ? "on" : "off") + ", survey every " +
                                       std::to_string(g_settings.survey_every) + " frames, rebuilds at most every " +
                                       std::to_string(g_settings.rebuild_frames) + " frames (" +
                                       std::to_string(g_settings.max_rebuilding) + " at a time), BLAS builds at most " +
                                       std::to_string(g_settings.blas_builds_per_frame) + " and " +
                                       std::to_string(g_settings.blas_triangles_per_frame) +
                                       " triangles a frame; using " +
                                       g_reflection.path().string() + ".");
  } else {
    g_capture_enabled = false;  // without reflection no pass is recognized
    Log(reshade::log::level::error, "No shader reflection, so no capture: " + g_reflection_error);
  }
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      Initialize(module);
      ff7rt::Descriptors::RegisterEvents();
      reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
      reshade::register_event<reshade::addon_event::execute_command_list>(OnExecuteCommandList);
      reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
      reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
      reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
      reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
      reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
      reshade::register_event<reshade::addon_event::dispatch_mesh>(OnDispatchMesh);
      reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
      reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
      reshade::register_event<reshade::addon_event::draw>(OnDraw);
      reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
      reshade::register_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
      reshade::register_event<reshade::addon_event::bind_vertex_buffers>(OnBindVertexBuffers);
      reshade::register_event<reshade::addon_event::bind_index_buffer>(OnBindIndexBuffer);
      reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(
          OnBindRenderTargetsAndDepthStencil);
      reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
      reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      ff7rt::Descriptors::UnregisterEvents();
      reshade::unregister_addon(module);
      if (g_adapter != nullptr) g_adapter->Release();
      break;
  }
  return TRUE;
}
