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
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <optional>
#include <reshade.hpp>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "command_lists.hpp"
#include "common/addon.hpp"
#include "common/dxc.hpp"
#include "common/game_code.hpp"
#include "common/key_name.hpp"
#include "common/layouts.hpp"
#include "common/links.hpp"
#include "common/recent.hpp"
#include "descriptor_mirror.hpp"
#include "dlss_fg.hpp"
#include "dlss_models.hpp"
#include "dlss_probe.hpp"
#include "ray_reconstruction.hpp"
#include "resolution_menu.hpp"
#include "rr_preset.hpp"
#include "texture_bias_code.hpp"

#ifdef FF7_MARKER_TRIAL
#include "marker_trial.hpp"
#endif
using namespace reshade::api;

extern "C" __declspec(dllexport) int FF7NM_DynamicFg(int target, bool* vsync) {
  return npcmotion::dlss_fg::DynamicFg(target, vsync);
}
static_assert(std::is_same_v<decltype(&FF7NM_DynamicFg), ff7r::links::DynamicFgFn>);

extern "C" __declspec(dllexport) int FF7NM_AdaptiveFg(int ceiling, int multiplier, int* maximum, int* applied,
                                                      bool* vsync) {
  return npcmotion::dlss_fg::AdaptiveFg(ceiling, multiplier, maximum, applied, vsync);
}
static_assert(std::is_same_v<decltype(&FF7NM_AdaptiveFg), ff7r::links::AdaptiveFgFn>);

extern "C" __declspec(dllexport) void FF7NM_MeshViews(void* api_device, unsigned long long table, unsigned count,
                                                      unsigned long long* views) {
  auto* dev = static_cast<device*>(api_device);
  auto* mirror = npcmotion::DescriptorMirror::Of(dev);
  if (!mirror || !table) return;
  descriptor_heap heap{};
  uint32_t offset = 0;
  dev->get_descriptor_heap_offset(descriptor_table{table}, 0, 0, &heap, &offset);
  if (!heap.handle) return;
  for (unsigned i = 0; i < count && i <= UINT32_MAX - offset; ++i) views[i] = mirror->View(heap, offset + i).handle;
}
static_assert(std::is_same_v<decltype(&FF7NM_MeshViews), ff7r::links::MeshViewsFn>);

// The camera cuts' calls for Ray Tracing (dlss_probe.cpp; common/links.hpp).
extern "C" unsigned long long FF7NM_CameraCuts();
extern "C" bool FF7NM_InCameraCut();
extern "C" void FF7NM_TestCut();  // ray_reconstruction.cpp
extern "C" unsigned long long FF7NM_RayReconstructionRuns(unsigned long long* dlss, bool* wanted);  // dlss_probe.cpp
extern "C" void FF7NM_RayReconstructionWhyNot(char* text, int size);  // ray_reconstruction.cpp

namespace {

namespace fs = std::filesystem;

constexpr char kCurrentBones[] = "BoneMatrices";
const char* const kViewVariables[5] = {"View_TemporalAAJitter", "View_TemporalAAParams", "View_MaterialTextureMipBias",
                                       "View_PreExposure", "View_TemporalSamplerBias"};
// Ray Reconstruction's view matrices, looked up separately: a shader without them keeps the values above.
// WorldToView = Translation(PreViewTranslation) * TranslatedWorldToView (Unreal's GetViewMatrix()), and ViewToClipNoAA
// is the unjittered projection matrix (Unreal's GetProjectionNoAAMatrix()), matching NVIDIA's official UE DLSS-RR
// plugin.
const char* const kViewMatrices[3] = {"View_TranslatedWorldToView", "View_ViewToClipNoAA", "View_PreViewTranslation"};
// The world's clock, looked up apart too: whether the world stood still while the camera was elsewhere.
const char* const kViewTime[1] = {"View_GameTime"};
// The frame's number, in every View of a frame the same: whose a draw is.
const char* const kViewFrame[1] = {"View_FrameNumber"};
constexpr char kPreviousBones[] = "PreviousBoneMatrices";

std::atomic<bool> g_enabled{true};
int g_toggle_key = 0;  // virtual-key code, 0 = none
bool g_log_stats = false;
// 1 = the game's animation budget; 0 = switched off at startup, so every character animates every frame.
int g_animation_budget = 1;
// Jitter positions per sequence (r.TemporalAASamples). The game keeps Unreal's 8 at every render scale, because its
// DLSS integration does not use the engine's temporal upscaling path, which would raise it (8 / scale^2, NVIDIA's
// guideline: 32 at 50%). 0 = the game's value. JitterKey switches between the two while playing.
int g_jitter_phases = 0;
int g_jitter_key = 0;
int32_t* g_taa_samples = nullptr;  // r.TemporalAASamples: [0] game thread, [1] render thread
int32_t* g_taa_method = nullptr;   // r.TemporalAA.Method (logged by the DLSS probe)
// The graphics options' two resolution limits in % (r.DynamicRes.MinScreenPercentage and MaxScreenPercentage), for
// HoldRenderSize.
float* g_least_size = nullptr;
float* g_most_size = nullptr;
std::atomic<bool> g_size_held{false};
int32_t g_game_samples = 8;
std::atomic<bool> g_jitter_on{false};
// Texture mip bias added to the game's own (ExtraMipBias; NaN or 0 = none, and the game's code is left alone). The
// game's materials use log2(render width / output width), -1 in DLSS Performance mode; NVIDIA's DLSS guide (3.5) asks
// for one level more, and if that shimmers, no less than log2(render / output). In game the extra level left the
// median texture detail unchanged and made about a tenth of the textured areas a little sharper (docs/recon.md).
// MipBiasKey switches the extra bias on and off while playing.
float g_extra_mip_bias = NAN;
int g_mip_bias_key = 0;
std::atomic<bool> g_mip_bias_on{false};
uint8_t* g_bias_site = nullptr;  // the game's stores of View.TemporalSamplerBias, redirected
float* g_bias_value = nullptr;   // {extra bias, 0, 0, 0}, read by the redirected stores every frame
// Characters the budget may interpolate on the frames it skips (a.Budget[For60FPS].MaxInterpolatedComponents,
// which the game sets to 0; UE's default is 16). -1 = leave the game's value.
int g_interpolated_characters = -1;
std::string g_budget_status = "the game's";
int g_pre_exposure_key = 0;
int g_rr_key = 0;  // switches DLSS Ray Reconstruction for the session (ray_reconstruction.hpp)
// RayReconstruction=-1 (the default): at each present, on while Ray Tracing has lighting that needs it.
bool g_rr_auto = false;

// Ray Tracing is loaded: in the combined add-on its part filled its links (common/addon.hpp); a separate add-on's
// DLL is in the process.
bool RayTracingLoaded() {
  return ff7r::links::SpecularHitDistance().Find() == ff7r::links::Found::kYes;
}
// Whether its lighting is on. (A separate Ray Tracing add-on from before that link: wherever it is loaded.)
bool LightingWanted() {
  auto& link = ff7r::links::LightingWanted();
  return link.Find() == ff7r::links::Found::kYes ? link.fn() : RayTracingLoaded();
}
int g_rr_guide_key = 0;  // development: steps through the guide views (off, diffuse, specular, normals, roughness,
                         // transparency)
int g_rr_transparency_key = 0;  // tests: switches the colour before transparency (ray_reconstruction.hpp)
// 1 = add 58% (Balanced) to the graphics options' dynamic resolution limits (resolution_menu.hpp).
bool g_balanced_step = true;
std::string g_menu_status = "the game's: 33, 50, 66, 100%";

// Values changed in the game's memory and what they held before, written back when ReShade unloads the add-on. The
// game creates a D3D12 device at startup only to destroy it again, so the add-on is loaded twice, and the second load
// has to find the game's own values.
struct SavedValue {
  int32_t* variable;
  int32_t original;
};
std::vector<SavedValue> g_saved_values;

void Remember(int32_t* variable) {
  for (const SavedValue& saved : g_saved_values)
    if (saved.variable == variable) return;
  g_saved_values.push_back({variable, *variable});
}

void RestoreGameValues() {
  for (auto it = g_saved_values.rbegin(); it != g_saved_values.rend(); ++it) *it->variable = it->original;
  g_saved_values.clear();
}

ff7r::Dxc g_reflection;
std::string g_reflection_error;

// Graphics pipelines whose vertex shader reads PreviousBoneMatrices, with the registers of both bone buffers.
struct SkinRegisters {
  ff7r::Binding current, previous;
  // The View uniform buffer and the byte offsets of the values the DLSS hooks read (kViewVariables order).
  ff7r::Binding view;
  uint32_t view_offsets[std::size(kViewVariables)] = {};
  bool has_view = false;
  uint32_t matrix_offsets[std::size(kViewMatrices)] = {};  // in the same View buffer
  bool has_matrices = false;
  uint32_t time_offset = 0;
  bool has_time = false;
  uint32_t frame_offset = 0;
  bool has_frame = false;
};
std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, SkinRegisters> g_skin_pipelines;
// Whether a pipeline is one of them, as each thread knows it. (Who changes the map says so: Skins::Changed.)
using Skins = ff7r::Recent<struct SkinPipelines, bool>;
// Vertex shaders seen so far, by a hash of their bytecode (many pipelines share one): registers, or none.
std::mutex g_shaders_mutex;
std::unordered_map<uint64_t, std::optional<SkinRegisters>> g_shaders;
// Where the View keeps its values, from the first shader that told all of it: the buffer is the engine's, the same for
// every shader. Null until then.
std::atomic<const SkinRegisters*> g_view_places{nullptr};
std::atomic<size_t> g_reflection_failures{0};

// A bone buffer as the draws see it: the buffer resource and the byte offset its view starts at.
struct BoneBuffer {
  uint64_t resource = 0;
  uint64_t offset = 0;
  bool operator==(const BoneBuffer&) const = default;
};
struct BoneBufferHash {
  size_t operator()(const BoneBuffer& b) const {
    return std::hash<uint64_t>()(b.resource) ^ (std::hash<uint64_t>()(b.offset) * 0x9E3779B97F4A7C15ull);
  }
};

// Statistics of a frame's draws.
struct Stats {
  uint32_t draws = 0;       // draws whose vertex shader reads PreviousBoneMatrices
  uint32_t fixed = 0;       // animation not updated this frame: previous bones replaced by the current ones
  uint32_t updated = 0;     // animation updated: left as the game bound it
  uint32_t same = 0;        // the game already bound the same buffer twice
  uint32_t unresolved = 0;  // a bone buffer descriptor could not be looked up
};

// The BoneMatrices buffers that the draws of one of the game's frames used, by the frame's number in the View buffer
// bound to them. Until 2026-12-25 one set was swapped for the next at each present. With frame generation a present
// comes in the middle of a frame's draws, and some come with no frame of the game's behind them.
struct BoneFrame {
  uint32_t number = 0;
  uint64_t order = 0;    // the how-manieth frame with skinned draws (from 1); 0: not used
  uint64_t present = 0;  // the presents before its latest draw
  std::unordered_set<BoneBuffer, BoneBufferHash> buffers;
  Stats stats;
};
constexpr uint32_t kFramesBack = 8;     // a frame's draws are compared with those of the latest of so many before it,
constexpr uint64_t kPresentsBack = 48;  // drawn at most so many presents ago: older buffers' memory may be another's
std::mutex g_bones_mutex;
BoneFrame g_bone_frames[8];
uint64_t g_frames = 0;  // the frames with skinned draws so far

// The frame's set, a new one at its first draw (in place of the oldest). Under g_bones_mutex.
BoneFrame& BonesOf(uint32_t number, uint64_t present) {
  BoneFrame* oldest = &g_bone_frames[0];
  for (BoneFrame& f : g_bone_frames) {
    if (f.order != 0 && f.number == number && present - f.present <= kPresentsBack) {
      f.present = present;
      return f;
    }
    if (f.order < oldest->order) oldest = &f;
  }
  oldest->number = number;
  oldest->order = ++g_frames;
  oldest->present = present;
  oldest->buffers.clear();
  oldest->stats = {};
  return *oldest;
}

// Whether the frame with skinned draws before `now` used the buffer as BoneMatrices too: the game has not updated the
// character's animation since. Under g_bones_mutex.
bool HeldBefore(const BoneFrame& now, const BoneBuffer& buffer) {
  const BoneFrame* before = nullptr;
  uint32_t least = kFramesBack + 1;
  for (const BoneFrame& f : g_bone_frames) {
    const uint32_t back = now.number - f.number;
    if (f.order == 0 || back == 0 || back >= least || now.present - f.present > kPresentsBack) continue;
    before = &f;
    least = back;
  }
  return before != nullptr && before->buffers.count(buffer) != 0;
}

// The latest complete frame's statistics (the one before the latest), and how many frames there were.
Stats LastFrame(uint64_t* frames) {
  std::lock_guard lock(g_bones_mutex);
  *frames = g_frames;
  for (const BoneFrame& f : g_bone_frames)
    if (f.order != 0 && f.order + 1 == g_frames) return f.stats;
  return {};
}

// Per command list: the bound graphics pipeline (if it skins with previous bones), root signature and tables, plus
// full D3D12 descriptor-heap / root-argument / PSO state so DLSS-FG's 8-bit UIAlpha compute pass can restore Unreal's
// command list bit-for-bit without clobbering subsequent draws (e.g. the final HDR UI composite).
struct RootBuffer {
  descriptor_type type = descriptor_type::constant_buffer;
  buffer_range range = {};
};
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
  ID3D12DescriptorHeap* srv_heap = nullptr;
  uint64_t srv_start = 0, srv_end = 0;
  ID3D12DescriptorHeap* smp_heap = nullptr;
  uint64_t smp_start = 0, smp_end = 0;
  BoundStage gfx, cmp;
};
CommandListData* DataOf(command_list* cmd_list) {
  return ff7r::OwnData<CommandListData>::Of(cmd_list);
}

CommandLists g_cmd_map;
std::atomic<ID3D12DescriptorHeap*> g_global_srv_heap{nullptr};
std::atomic<ID3D12DescriptorHeap*> g_global_smp_heap{nullptr};
std::atomic<uint32_t> g_srv_desc_inc{0};
std::atomic<uint32_t> g_smp_desc_inc{0};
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
    uint32_t inc = g_srv_desc_inc.load(std::memory_order_relaxed);
    if (inc == 0) {
      auto* d3d = reinterpret_cast<ID3D12Device*>(dev->get_native());
      if (d3d) {
        inc = d3d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_srv_desc_inc.store(inc, std::memory_order_relaxed);
      }
    }
    data->srv_heap = h;
    data->srv_start = start;
    data->srv_end = start + uint64_t{d.NumDescriptors} * inc;
    g_global_srv_heap.store(h, std::memory_order_relaxed);
  } else if (d.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
    uint32_t inc = g_smp_desc_inc.load(std::memory_order_relaxed);
    if (inc == 0) {
      auto* d3d = reinterpret_cast<ID3D12Device*>(dev->get_native());
      if (d3d) {
        inc = d3d->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        g_smp_desc_inc.store(inc, std::memory_order_relaxed);
      }
    }
    data->smp_heap = h;
    data->smp_start = start;
    data->smp_end = start + uint64_t{d.NumDescriptors} * inc;
    g_global_smp_heap.store(h, std::memory_order_relaxed);
  }
}

using ff7r::KeyPressed;
ff7r::Part g_part("NpcMotion");  // its log lines and settings
namespace code = ff7r::game_code;

void* BeginUiAlphaDispatch(void* cmd_buf) {
  t_in_uialpha = true;
  return g_cmd_map.Acquire(cmd_buf, t_last_cmd);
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
  ID3D12DescriptorHeap* srv_h = data->srv_heap ? data->srv_heap : g_global_srv_heap.load(std::memory_order_relaxed);
  ID3D12DescriptorHeap* smp_h = data->smp_heap ? data->smp_heap : g_global_smp_heap.load(std::memory_order_relaxed);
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
      const D3D12_GPU_VIRTUAL_ADDRESS va = BufferGpuVa(data->gfx.buffers[i].range);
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
      const D3D12_GPU_VIRTUAL_ADDRESS va = BufferGpuVa(data->cmp.buffers[i].range);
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

// Presents so far (every one, also those of frames that DLSS frame generation adds: not a count of the game's frames).
std::atomic<uint64_t> g_presents{0};
int g_probe_key = 0;

// ---------------------------------------------------------------------------------------------
// Configuration

void SetEnabled(bool enabled) {
  g_enabled = enabled;
  g_part.WriteIniInt(L"Enabled", enabled ? 1 : 0);
  g_part.Log(reshade::log::level::info, enabled ? "Fix on." : "Fix off.");
}

// ---------------------------------------------------------------------------------------------
// Console variables: animation budget, jitter sequence, texture mip bias

// Writes an integer console variable before the world exists, after checking that it holds a plausible value.
bool SetIntVariable(const wchar_t* name, int32_t lo, int32_t hi, int32_t value, int32_t* before) {
  auto* const variable = static_cast<int32_t*>(code::FindVariableRef(code::GameImage(), name));
  if (variable == nullptr || *variable < lo || *variable > hi) return false;
  *before = *variable;
  Remember(variable);
  *variable = value;
  return true;
}

// The budget allocator copies a.Budget.* (or a.BudgetFor60FPS.*, the game picks one per allocator) into its own
// parameters when it is set up, so both are changed before any world exists.
void ApplyInterpolation() {
  if (g_interpolated_characters < 0) return;
  int32_t before = 0, before60 = 0;
  const bool a = SetIntVariable(L"a.Budget.MaxInterpolatedComponents", 0, 100000, g_interpolated_characters, &before);
  const bool b =
      SetIntVariable(L"a.BudgetFor60FPS.MaxInterpolatedComponents", 0, 100000, g_interpolated_characters, &before60);
  if (a && b) {
    g_budget_status = "on, interpolating up to " + std::to_string(g_interpolated_characters) + " characters";
    g_part.Log(reshade::log::level::info, "Animation budget interpolates up to " +
                                              std::to_string(g_interpolated_characters) +
                                              " characters (the game's values were " + std::to_string(before) +
                                              " and " + std::to_string(before60) + ").");
  } else {
    g_budget_status = "interpolation could not be set";
    g_part.Log(reshade::log::level::warning, "Animation budget: MaxInterpolatedComponents not found or unexpected.");
  }
}

// Switches the animation budget allocator off before any character exists (UE: "should be set when there are no
// running skeletal meshes"). FAnimationBudgetAllocator::Update skips all budgeting while a.Budget.Enabled is not 1.
void ApplyAnimationBudget() {
  ApplyInterpolation();
  if (g_animation_budget != 0) return;
  auto* const enabled = static_cast<int32_t*>(code::FindVariableRef(code::GameImage(), L"a.Budget.Enabled"));
  if (enabled == nullptr) {
    g_budget_status = "could not be switched off (a.Budget.Enabled not found)";
    g_part.Log(reshade::log::level::warning, "Animation budget: a.Budget.Enabled not found; left as the game set it.");
    return;
  }
  if (*enabled != 0 && *enabled != 1) {
    g_budget_status = "could not be switched off (unexpected value)";
    g_part.Log(reshade::log::level::warning, "Animation budget: unexpected a.Budget.Enabled value " +
                                                 std::to_string(*enabled) + "; left as the game set it.");
    return;
  }
  const int32_t before = *enabled;
  Remember(enabled);
  *enabled = 0;
  g_budget_status = "off: every character animates every frame";
  g_part.Log(reshade::log::level::info,
             "Animation budget switched off (a.Budget.Enabled was " + std::to_string(before) + ").");
}

void SetJitterPhases(bool on) {
  if (g_taa_samples == nullptr || g_jitter_phases <= 0) return;
  const int32_t value = on ? g_jitter_phases : g_game_samples;
  Remember(&g_taa_samples[0]);
  Remember(&g_taa_samples[1]);
  g_taa_samples[0] = value;
  g_taa_samples[1] = value;
  g_jitter_on = on;
  g_part.Log(reshade::log::level::info, "Jitter sequence: " + std::to_string(value) + " positions (" +
                                            (on ? "JitterPhases" : "the game's") + "; the game's is " +
                                            std::to_string(g_game_samples) + ").");
}

// The game's console variables that this part reads or changes, and the jitter's length.
void ApplyVariables() {
  // TAutoConsoleVariables: the pointer to their values at +0x10 of their objects.
  const wchar_t* const names[4] = {L"r.TemporalAASamples", L"r.TemporalAA.Method", L"r.DynamicRes.MinScreenPercentage",
                                   L"r.DynamicRes.MaxScreenPercentage"};
  uint8_t* objects[4];
  code::FindAutoVariables(code::GameImage(), names, 4, objects);
  const auto values = [&](int i) {
    return objects[i] != nullptr ? *reinterpret_cast<int32_t* const*>(objects[i] + code::kAutoVariableData) : nullptr;
  };
  g_taa_samples = values(0);
  g_taa_method = values(1);
  g_least_size = reinterpret_cast<float*>(values(2));
  g_most_size = reinterpret_cast<float*>(values(3));
  if (g_least_size == nullptr || g_most_size == nullptr) {
    g_least_size = g_most_size = nullptr;
    g_part.Log(reshade::log::level::warning,
               "The dynamic resolution limits were not found (another game version?). For Ray Reconstruction set both "
               "to one value in the graphics options.");
  }
  npcmotion::dlss_probe::SetConsoleVariables(g_taa_samples, g_taa_method);
  if (g_taa_samples == nullptr || g_taa_samples[1] < 1 || g_taa_samples[1] > 255) {
    if (g_jitter_phases > 0)
      g_part.Log(reshade::log::level::warning, "r.TemporalAASamples not found; jitter left as is.");
    g_taa_samples = nullptr;
    return;
  }
  g_game_samples = g_taa_samples[1];
  if (g_jitter_phases > 0) SetJitterPhases(true);
}

// ---------------------------------------------------------------------------------------------
// One render size while Ray Reconstruction is on

// Between the graphics options' two limits the game's dynamic resolution moves the render size with the load. Ray
// Reconstruction takes frames of one size, and each size anew is another feature without a history
// (ray_reconstruction.cpp, SizeStays). So while it is on the upper limit is held at the lower, in the render
// thread's copy of the variable, which is the one the resolution is set by. The game thread's copy stays the game's:
// what the player chooses meanwhile, and what to go back to. (Not where the game draws its characters without DLSS,
// with another anti-aliasing chosen.) At each present.
void HoldRenderSize() {
  if (g_most_size == nullptr) return;
  static uint64_t evaluations = 0, frames_then = 0;
  static int lines = 0;
  uint64_t frames = 0;
  LastFrame(&frames);
  if (const uint64_t now = npcmotion::dlss_probe::Evaluations(); now != evaluations) {
    evaluations = now;
    frames_then = frames;
  }
  const auto read = [](float& value) { return std::atomic_ref<float>(value).load(std::memory_order_relaxed); };
  const float least = read(g_least_size[1]), most = read(g_most_size[0]);
  const bool hold =
      npcmotion::rr::OneSize() && evaluations != 0 && frames - frames_then < 120 && least > 0 && least < most;
  if (!hold && !g_size_held) return;
  const float limit = hold ? least : most;
  if (read(g_most_size[1]) != limit) std::atomic_ref<float>(g_most_size[1]).store(limit, std::memory_order_relaxed);
  static float held_at = 0;
  if (hold == g_size_held && (!hold || held_at == least)) return;
  g_size_held = hold;
  held_at = hold ? least : 0;
  char line[200];
  if (hold)
    snprintf(line, sizeof(line),
             "Render size: %g%%, the lower of the dynamic resolution's limits (the upper: %g%%), while Ray "
             "Reconstruction is on: it takes frames of one size.",
             least, most);
  else snprintf(line, sizeof(line), "Render size: between the dynamic resolution's limits again (up to %g%%).", most);
  if (lines++ < 20) g_part.Log(reshade::log::level::info, line);
}

// ---------------------------------------------------------------------------------------------
// Texture mip bias

// The game's materials sample every texture through one shared anisotropic sampler with the bias in
// View.TemporalSamplerBias.y (r.MipMapLODBias does not reach them). Its jitter setup fills TemporalSamplerBias with
// (scale, log2(scale), scale, log2(scale)), scale = render width / output width: -1 in DLSS Performance mode, where
// NVIDIA's DLSS guide (3.5) asks for log2(scale) - 1. The add-on sends the four stores (rbx = the view) to a routine
// that adds the extra bias to .y and .w when the game's own value is negative, i.e. while the image is upscaled. The
// routine (texture_bias_code.hpp) reads the extra bias from memory every frame, so changing it applies from the next
// frame.
namespace bias = npcmotion::texture_bias;
uint8_t g_bias_original[bias::kPatchSize];

// The stores, if they occur exactly once in the game's code.
uint8_t* FindBiasStores() {
  const code::Section& text = code::GameImage().text;
  uint8_t* found = nullptr;
  for (size_t i = 0; i + sizeof(bias::kStores) <= text.initialized; ++i) {
    if (text.begin[i] != bias::kStores[0] || memcmp(text.begin + i, bias::kStores, sizeof(bias::kStores)) != 0)
      continue;
    if (found != nullptr) return nullptr;
    found = text.begin + i;
  }
  return found;
}

// At startup, before the game renders (no thread is in the stores while they are replaced).
bool RedirectBiasStores() {
  uint8_t* const match = FindBiasStores();
  if (match == nullptr) return false;
  uint8_t* const site = match + bias::kPatchOffset;
  // The routine's page and the constant's page. Never freed: a thread could still be in the routine when the stores
  // are put back at unload.
  auto* const routine =
      static_cast<uint8_t*>(VirtualAlloc(nullptr, 2 * bias::kConstantOffset, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  if (routine == nullptr) return false;
  memcpy(routine, bias::kRoutine, sizeof(bias::kRoutine));
  const uint64_t back = reinterpret_cast<uint64_t>(site + bias::kPatchSize);
  memcpy(routine + sizeof(bias::kRoutine), &back, sizeof(back));
  DWORD old;
  if (!VirtualProtect(routine, bias::kConstantOffset, PAGE_EXECUTE_READ, &old)) {
    VirtualFree(routine, 0, MEM_RELEASE);
    return false;
  }
  g_bias_value = reinterpret_cast<float*>(routine + bias::kConstantOffset);  // zeroed: no extra bias yet
  uint8_t jump[bias::kPatchSize];
  memset(jump, 0xCC, sizeof(jump));  // after the jump: never reached
  const uint8_t jmp_rip[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
  memcpy(jump, jmp_rip, sizeof(jmp_rip));
  const uint64_t target = reinterpret_cast<uint64_t>(routine);
  memcpy(jump + sizeof(jmp_rip), &target, sizeof(target));
  memcpy(g_bias_original, site, bias::kPatchSize);
  if (!code::WriteCode(site, jump, bias::kPatchSize)) return false;
  g_bias_site = site;
  return true;
}

void RestoreBiasStores() {
  if (g_bias_site == nullptr) return;
  code::WriteCode(g_bias_site, g_bias_original, bias::kPatchSize);
  g_bias_site = nullptr;
}

void SetMipBias(bool on) {
  if (g_bias_value == nullptr) return;
  std::atomic_ref<float>(*g_bias_value).store(on ? g_extra_mip_bias : 0.0f);
  g_mip_bias_on = on;
  char line[160];
  snprintf(line, sizeof(line), "Extra texture mip bias: %.2f (%s)", on ? g_extra_mip_bias : 0.0f,
           on ? "ExtraMipBias" : "the game's bias only");
  g_part.Log(reshade::log::level::info, line);
}

void ApplyMipBias() {
  if (std::isnan(g_extra_mip_bias) || g_extra_mip_bias == 0.0f) return;
  if (!RedirectBiasStores()) {
    g_part.Log(reshade::log::level::warning,
               "The game's texture bias code was not found (another game version?); textures keep the game's bias.");
    return;
  }
  SetMipBias(true);
}

// ---------------------------------------------------------------------------------------------
// Dynamic resolution limits: 58% (Balanced) in the graphics options (resolution_menu.hpp)

namespace menu = npcmotion::resolution_menu;
uint8_t* g_menu_sites[4] = {};  // the four loads of the lists' bounds, redirected to the add-on's list
int32_t g_menu_original[4] = {};

// At startup, before the menu exists (no thread is in the loops while they are changed).
bool AddBalancedStep(std::string* error) {
  const code::Image& image = code::GameImage();
  uintptr_t lists = 0;
  if (!menu::FindLists(image.rdata.begin, image.rdata.initialized, reinterpret_cast<uintptr_t>(image.rdata.begin),
                       &lists)) {
    *error = "the menu's lists of limits were not found";
    return false;
  }
  menu::Sites found;
  if (!menu::FindSites(image.text.begin, image.text.initialized, reinterpret_cast<uintptr_t>(image.text.begin), lists,
                       &found)) {
    *error = "the menu code that copies the limits was not found";
    return false;
  }
  uint8_t* const sites[4] = {image.text.begin + found.upper_begin, image.text.begin + found.upper_end,
                             image.text.begin + found.lower_begin, image.text.begin + found.lower_end};
  // The add-on's list. Never freed, like the bias routine: if the loads could not be put back at unload, the menu,
  // which copies the list whenever it opens, still reads it.
  auto* const steps = static_cast<uint8_t*>(menu::AllocateNear(sites[0], sizeof(menu::kSteps)));
  if (steps == nullptr) {
    *error = "no memory within reach of the menu code";
    return false;
  }
  memcpy(steps, menu::kSteps, sizeof(menu::kSteps));
  DWORD old;
  VirtualProtect(steps, sizeof(menu::kSteps), PAGE_READONLY, &old);
  const uintptr_t begin = reinterpret_cast<uintptr_t>(steps), end = begin + sizeof(menu::kSteps);
  const uintptr_t targets[4] = {begin, end, begin, end};
  int32_t disp[4];
  for (int i = 0; i < 4; ++i) {
    if (!menu::Displacement(reinterpret_cast<uintptr_t>(sites[i]), targets[i], &disp[i])) {
      *error = "the add-on's list is out of reach of the menu code";
      return false;
    }
  }
  for (int i = 0; i < 4; ++i) {
    memcpy(&g_menu_original[i], sites[i] + 3, 4);
    if (!code::WriteCode(sites[i] + 3, &disp[i], 4)) {
      for (int k = 0; k < i; ++k) code::WriteCode(sites[k] + 3, &g_menu_original[k], 4);
      *error = "the menu code could not be changed";
      return false;
    }
    g_menu_sites[i] = sites[i];
  }
  char line[200];
  snprintf(line, sizeof(line), "Dynamic resolution limits: 58%% added (menu loads at +0x%zX, +0x%zX, +0x%zX, +0x%zX).",
           static_cast<size_t>(sites[0] - reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr))),
           static_cast<size_t>(sites[1] - reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr))),
           static_cast<size_t>(sites[2] - reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr))),
           static_cast<size_t>(sites[3] - reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr))));
  g_part.Log(reshade::log::level::info, line);
  return true;
}

void RestoreMenuSteps() {
  for (int i = 0; i < 4; ++i) {
    if (g_menu_sites[i] == nullptr) continue;
    code::WriteCode(g_menu_sites[i] + 3, &g_menu_original[i], 4);
    g_menu_sites[i] = nullptr;
  }
}

void ApplyBalancedStep() {
  if (!g_balanced_step) return;
  std::string error;
  if (AddBalancedStep(&error)) {
    g_menu_status = "33, 50, 58, 66, 100% (58% = Balanced)";
  } else {
    g_menu_status = "the game's (" + error + ")";
    g_part.Log(reshade::log::level::warning, "Dynamic resolution limits: " + error +
                                                 " (another game version?); the menu keeps "
                                                 "the game's 33, 50, 66 and 100%.");
  }
}

void OnInitDevice(device*) {
  static std::once_flag once;
  std::call_once(once, [] {
    ApplyAnimationBudget();
    ApplyVariables();
    ApplyMipBias();
    ApplyBalancedStep();
  });
}

// ---------------------------------------------------------------------------------------------
// Pipelines

uint64_t Fnv1a(const void* data, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  uint64_t hash = 0xCBF29CE484222325ull;
  for (size_t i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 0x100000001B3ull;
  return hash ^ size;
}

bool Contains(const void* data, size_t size, const char* text) {
  const size_t length = strlen(text);
  const auto* bytes = static_cast<const char*>(data);
  for (size_t i = 0; i + length <= size; ++i)
    if (bytes[i] == text[0] && memcmp(bytes + i, text, length) == 0) return true;
  return false;
}

std::optional<SkinRegisters> InspectVertexShader(const shader_desc& vs) {
  const uint64_t hash = Fnv1a(vs.code, vs.code_size);
  {
    std::lock_guard lock(g_shaders_mutex);
    if (const auto it = g_shaders.find(hash); it != g_shaders.end()) return it->second;
  }
  std::optional<SkinRegisters> result;
  // The resource names are in the DXIL metadata, so most shaders are ruled out without reflection.
  if (Contains(vs.code, vs.code_size, kPreviousBones)) {
    const ff7r::Dxc::Scope shared_parse;  // the questions below: one parse of the shader by dxcompiler
    SkinRegisters regs;
    if (g_reflection.FindPair(vs.code, vs.code_size, kCurrentBones, kPreviousBones, &regs.current, &regs.previous)) {
      regs.has_view = g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewVariables,
                                                 std::size(kViewVariables), &regs.view, regs.view_offsets);
      ff7r::Binding matrices;
      regs.has_matrices = regs.has_view &&
                          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewMatrices,
                                                     std::size(kViewMatrices), &matrices, regs.matrix_offsets) &&
                          matrices.reg == regs.view.reg && matrices.space == regs.view.space;
      ff7r::Binding time;
      regs.has_time =
          regs.has_view &&
          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewTime, 1, &time, &regs.time_offset) &&
          time.reg == regs.view.reg && time.space == regs.view.space;
      ff7r::Binding frame;
      regs.has_frame =
          regs.has_view &&
          g_reflection.FindConstants(vs.code, vs.code_size, "View", kViewFrame, 1, &frame, &regs.frame_offset) &&
          frame.reg == regs.view.reg && frame.space == regs.view.space;
      result = regs;
      if (regs.has_matrices && regs.has_frame) {
        static SkinRegisters places;
        static std::once_flag once;
        std::call_once(once, [&] {
          places = regs;
          g_view_places.store(&places, std::memory_order_release);
        });
      }
    } else ++g_reflection_failures;
  }
  std::lock_guard lock(g_shaders_mutex);
  g_shaders.emplace(hash, result);
  return result;
}

void OnInitPipeline(device*, pipeline_layout, uint32_t subobject_count, const pipeline_subobject* subobjects,
                    pipeline pipeline) {
  for (uint32_t i = 0; i < subobject_count; ++i) {
    if (subobjects[i].type != pipeline_subobject_type::vertex_shader) continue;
    const auto* vs = static_cast<const shader_desc*>(subobjects[i].data);
    if (vs == nullptr || vs->code == nullptr || vs->code_size == 0) return;
    if (const std::optional<SkinRegisters> regs = InspectVertexShader(*vs)) {
      std::unique_lock lock(g_pipelines_mutex);
      g_skin_pipelines[pipeline.handle] = *regs;
      Skins::Changed();
    }
    return;
  }
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  if (g_skin_pipelines.erase(pipeline.handle) != 0) Skins::Changed();
}

// ---------------------------------------------------------------------------------------------
// Command lists

void OnInitCommandList(command_list* cmd_list) {
  auto* data = ff7r::OwnData<CommandListData>::Create(cmd_list);
  data->native_list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  data->key = g_cmd_map.Add(cmd_list, data->native_list, data);
}

void OnDestroyCommandList(command_list* cmd_list) {
  g_cmd_map.Remove(cmd_list, reinterpret_cast<void*>(cmd_list->get_native()));
  ff7r::OwnData<CommandListData>::Destroy(cmd_list);
}

void OnResetCommandList(command_list* cmd_list) {
  if (t_last_cmd.list == cmd_list) t_last_cmd = {};
  auto* data = DataOf(cmd_list);
  if (data == nullptr) return;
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
  data->skinned = Skins::Of(pipeline.handle, [&] {
    std::shared_lock lock(g_pipelines_mutex);
    return g_skin_pipelines.count(pipeline.handle) != 0;
  });
  if (!data->skinned) return;
  std::shared_lock lock(g_pipelines_mutex);
  const auto it = g_skin_pipelines.find(pipeline.handle);
  data->skinned = it != g_skin_pipelines.end();
  if (data->skinned) data->registers = it->second;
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
  if (data == nullptr || update.count == 0) return;
  const bool is_buf = update.type == descriptor_type::constant_buffer ||
                      update.type == descriptor_type::buffer_shader_resource_view ||
                      update.type == descriptor_type::buffer_unordered_access_view;
  if (is_buf) {
    const buffer_range range = static_cast<const buffer_range*>(update.descriptors)[0];
    if ((stages & shader_stage::all_graphics) != 0) {
      if (data->gfx.layout != layout) {
        data->gfx.Clear();
        data->gfx.layout = layout;
      }
      if (data->gfx.buffers.size() <= param) data->gfx.buffers.resize(param + 1);
      data->gfx.buffers[param] = {update.type, range};
    }
    if ((stages & shader_stage::compute) != 0) {
      if (data->cmp.layout != layout) {
        data->cmp.Clear();
        data->cmp.layout = layout;
      }
      if (data->cmp.buffers.size() <= param) data->cmp.buffers.resize(param + 1);
      data->cmp.buffers[param] = {update.type, range};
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
  const SkinRegisters* const at = g_view_places.load(std::memory_order_acquire);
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
  {
    std::lock_guard lock(g_bones_mutex);
    BoneFrame& now = BonesOf(frame, g_presents.load());
    ++now.stats.draws;
    if (!resolved) {
      ++now.stats.unresolved;
      return;
    }
    now.buffers.insert(current);
    if (current == previous) {
      ++now.stats.same;
      return;
    }
    if (!HeldBefore(now, current)) {
      ++now.stats.updated;
      return;
    }
    ++now.stats.fixed;
  }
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
    npcmotion::dlss_fg::OnBarrier(res, prev, next);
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
    if (auto* data = DataOf(cmd_list)) t_last_cmd = data->key;
    const resource res = cmd_list->get_device()->get_resource_from_view(rtv);
    if (res.handle != 0) npcmotion::dlss_fg::OnClearRtv(reinterpret_cast<void*>(res.handle), color);
  }
  return false;
}

void RrLog(int level, const char* text) {
  g_part.Log(level >= 2   ? reshade::log::level::error
             : level == 1 ? reshade::log::level::warning
                          : reshade::log::level::info,
             text);
}

// ---------------------------------------------------------------------------------------------
// Frames, keys and overlay

// For this session only, like the jitter and mip bias switches. (Saving 0 would leave the hooks out at the next start,
// and with them this switch.)
void SetPassPreExposure(bool pass) {
  npcmotion::dlss_probe::SetPassPreExposure(pass);
  g_part.Log(reshade::log::level::info, pass ? "Pre-exposure: the engine's value is passed to DLSS."
                                             : "Pre-exposure: left as the game passes it (1).");
}

void OnPresent([[maybe_unused]] command_queue* queue, [[maybe_unused]] swapchain* chain, const rect*, const rect*,
               uint32_t, const rect*) {
#ifdef FF7_MARKER_TRIAL
  {
    std::lock_guard guard(marker_trial::lock);
    auto* back = reinterpret_cast<ID3D12Resource*>(chain->get_current_back_buffer().handle);
    const auto d = back->GetDesc();
    const bool hdr = d.Format == DXGI_FORMAT_R10G10B10A2_UNORM && marker_trial::Supported(d.Width, d.Height);
    marker_trial::backWidth = hdr ? static_cast<UINT>(d.Width) : 0;
    marker_trial::backHeight = hdr ? d.Height : 0;
    if (!hdr) marker_trial::trial.first = true;
    if (!marker_trial::trial.first && hdr) {
      auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(queue->get_immediate_command_list()->get_native());
      marker_trial::trial.Run(list, back, D3D12_RESOURCE_STATE_PRESENT, false);
      queue->flush_immediate_command_list();
    }
  }
#endif
  npcmotion::dlss_probe::OnPresent(++g_presents);
  npcmotion::dlss_fg::OnPresent(g_presents);
  npcmotion::rr::TraceMarker("present");
  static bool probe_down = false, jitter_down = false, pre_exposure_down = false, mip_bias_down = false;
  if (KeyPressed(g_probe_key, probe_down) && npcmotion::dlss_probe::logging()) npcmotion::dlss_probe::Arm(120);
  if (KeyPressed(g_jitter_key, jitter_down)) SetJitterPhases(!g_jitter_on);
  if (KeyPressed(g_mip_bias_key, mip_bias_down)) SetMipBias(!g_mip_bias_on);
  if (KeyPressed(g_pre_exposure_key, pre_exposure_down) && npcmotion::dlss_probe::enabled())
    SetPassPreExposure(!npcmotion::dlss_probe::pass_pre_exposure());
  static bool rr_down = false, rr_guide_down = false;
  if (KeyPressed(g_rr_key, rr_down) && npcmotion::dlss_probe::enabled()) {
    g_rr_auto = false;
    npcmotion::rr::SetWanted(!npcmotion::rr::wanted());
  }
  if (g_rr_auto) npcmotion::rr::SetWanted(LightingWanted());
  HoldRenderSize();
  if (KeyPressed(g_rr_guide_key, rr_guide_down)) npcmotion::rr::SetGuideView(npcmotion::rr::guide_view() + 1);
  static bool rr_transparency_down = false;
  if (KeyPressed(g_rr_transparency_key, rr_transparency_down))
    npcmotion::rr::SetTransparencyGuide(!npcmotion::rr::transparency_guide());
  static bool toggle_down = false;
  if (KeyPressed(g_toggle_key, toggle_down)) SetEnabled(!g_enabled);

  if (!g_log_stats) return;
  static uint64_t last_frames = 0;
  uint64_t frames = 0;
  const Stats stats = LastFrame(&frames);
  if (frames - last_frames >= 600) {
    static auto last_time = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(now - last_time).count();
    const double fps = seconds > 0.5 ? static_cast<double>(frames - last_frames) / seconds : 0.0;
    last_time = now;
    last_frames = frames;
    size_t pipelines;
    {
      std::shared_lock lock(g_pipelines_mutex);
      pipelines = g_skin_pipelines.size();
    }
    // The texture bias is read from the View buffer, which only the DLSS hooks do.
    char bias_text[16] = "n/a";
    if (npcmotion::dlss_probe::enabled())
      snprintf(bias_text, sizeof(bias_text), "%.2f", npcmotion::dlss_probe::LatestViewValues().sampler_bias[1]);
    char line[360];
    snprintf(line, sizeof(line),
             "frame %llu (%.1f fps): %u skinned draws, %u not updated (%s), %u updated, %u already still, "
             "%u unresolved; %zu skinned pipelines; animation budget %s; texture bias %s",
             static_cast<unsigned long long>(frames), fps, stats.draws, stats.fixed, g_enabled ? "fixed" : "fix off",
             stats.updated, stats.same, stats.unresolved, pipelines, g_animation_budget != 0 ? "on" : "off", bias_text);
    g_part.Log(reshade::log::level::info, line);
  }
}

void OnOverlay(effect_runtime*) {
  bool enabled = g_enabled;
  if (ImGui::Checkbox("Fix motion vectors of characters with skipped animation", &enabled)) SetEnabled(enabled);
  ImGui::SetItemTooltip(
      "On frames where the game did not update a character's animation, its motion vectors repeat the last\n"
      "update's movement. With this on, they only carry the character's movement through the world.");
  if (g_toggle_key != 0) ImGui::Text("Toggle key: %s", ff7r::KeyName(g_toggle_key).c_str());

  ImGui::Spacing();
  ImGui::TextWrapped("Animation budget: %s", g_budget_status.c_str());
  ImGui::SetItemTooltip("AnimationBudget in the INI takes effect at the next start.");
  ImGui::TextWrapped("Dynamic resolution limits in the graphics options: %s", g_menu_status.c_str());
  ImGui::SetItemTooltip(
      "BalancedStep in the ini adds 58%% at startup. Setting both limits to 58%% gives DLSS Balanced\n"
      "(1/1.7 of the output size per axis).");
  if (g_size_held)
    ImGui::TextWrapped("Render size: held at the lower limit (%g%%) while Ray Reconstruction is on", g_least_size[1]);
  if (!g_reflection.initialized()) ImGui::TextWrapped("Not working: %s", g_reflection_error.c_str());
  if (g_jitter_phases > 0 && g_taa_samples != nullptr) {
    bool on = g_jitter_on;
    if (ImGui::Checkbox("Longer jitter sequence for DLSS", &on)) SetJitterPhases(on);
    ImGui::SetItemTooltip("%d jitter positions instead of the game's %d (r.TemporalAASamples).", g_jitter_phases,
                          g_game_samples);
  }
  if (g_jitter_phases > 0 && g_jitter_key != 0)
    ImGui::Text("Jitter toggle key: %s", ff7r::KeyName(g_jitter_key).c_str());
  if (g_bias_value != nullptr) {
    bool on = g_mip_bias_on;
    if (ImGui::Checkbox("Extra texture mip bias for DLSS", &on)) SetMipBias(on);
    ImGui::SetItemTooltip(
        "The game samples textures with a bias of log2(render width / output width), -1 in\n"
        "Performance mode. NVIDIA's DLSS guide asks for one level more (-1 here).");
    static float pending = NAN;
    if (std::isnan(pending)) pending = g_extra_mip_bias;
    ImGui::SliderFloat("Extra mip bias", &pending, -2.0f, 0.0f, "%.2f");
    const bool edited = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SetItemTooltip(
        "Saved as ExtraMipBias in the ini. At 0 the add-on leaves the game's code alone from the\n"
        "next start, and these controls are not shown.");
    if (edited) {
      g_extra_mip_bias = pending;
      g_part.WriteIniFloat(L"ExtraMipBias", pending);
      if (g_mip_bias_on) SetMipBias(true);
    }
    if (npcmotion::dlss_probe::enabled())
      ImGui::Text("Texture bias in use: %.2f", npcmotion::dlss_probe::LatestViewValues().sampler_bias[1]);
    if (g_mip_bias_key != 0) ImGui::Text("Mip bias toggle key: %s", ff7r::KeyName(g_mip_bias_key).c_str());
  }
  if (npcmotion::dlss_probe::enabled()) {
    bool pass = npcmotion::dlss_probe::pass_pre_exposure();
    if (ImGui::Checkbox("Pass the engine's pre-exposure to DLSS", &pass)) SetPassPreExposure(pass);
    ImGui::SetItemTooltip(
        "The game tells DLSS 1 although Unreal scales the scene colour by View.PreExposure.\n"
        "NVIDIA's DLSS guide: a pre-exposure must be passed at every evaluation.");
    if (g_pre_exposure_key != 0) ImGui::Text("Pre-exposure toggle key: %s", ff7r::KeyName(g_pre_exposure_key).c_str());
    ImGui::TextWrapped("DLSS: %s", npcmotion::dlss_probe::Mode().c_str());
    ImGui::SetItemTooltip(
        "The mode is NVIDIA's quality mode the game created DLSS with; the game picks it from the\n"
        "render scale (from 0.58 Balanced, from 0.66 Quality).");
    ImGui::Spacing();
    bool rr = npcmotion::rr::wanted();
    if (ImGui::Checkbox("DLSS Ray Reconstruction instead of super resolution", &rr)) {
      g_rr_auto = false;
      npcmotion::rr::SetWanted(rr);
    }
    ImGui::SetItemTooltip(
        "%s",
        RayTracingLoaded()
            ? "Our ray-traced lighting needs it. By default it runs only while that lighting is on: it costs about\n"
              "2 ms a frame at 4K, and the game's own lighting does without. This box decides for the session."
            : "NVIDIA's model for ray-traced light. The game's own lighting does without, and it costs about 2 ms a\n"
              "frame at 4K, so it is off. This box tries it for the session.");

    int sr = dlss_models::SrIndex(npcmotion::dlss_probe::SrPreset());
    ImGui::BeginDisabled(rr && !g_rr_auto);  // (chosen with the lighting on, it is for when that is off)
    if (ImGui::Combo("Super Resolution preset", &sr, dlss_models::kSrNames, dlss_models::kSrCount)) {
      npcmotion::dlss_probe::SetSrPreset(dlss_models::kSrChoices[sr]);
      g_part.WriteIniInt(L"SuperResolutionPreset", npcmotion::dlss_probe::SrPreset());
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", dlss_models::kSrHelp);
    int rr_index = dlss_models::RrIndex(static_cast<int>(npcmotion::rr::PresetSetting()));
    const wchar_t* const letters[] = {L"Auto", L"D", L"E", L"F"};
    if (ImGui::Combo("Ray Reconstruction preset", &rr_index, dlss_models::kRrNames, dlss_models::kRrCount)) {
      npcmotion::rr::SetPreset(dlss_models::kRrChoices[rr_index]);
      g_part.WriteIniString(L"RayReconstructionPreset", letters[rr_index]);
    }
    ImGui::SetItemTooltip("%s", dlss_models::kRrHelp);
    ImGui::TextWrapped("Restart after changing presets. Ray Reconstruction replaces Super Resolution while active.");
    ImGui::TextWrapped("Ray Reconstruction: %s", npcmotion::rr::Status().c_str());
    if (g_rr_key != 0) ImGui::Text("Ray Reconstruction toggle key: %s", ff7r::KeyName(g_rr_key).c_str());
  }
  ImGui::Spacing();
  ImGui::BeginDisabled(!npcmotion::dlss_fg::can_request_ui());
  bool fg_preset_b = npcmotion::dlss_fg::preset_b();
  if (ImGui::Checkbox("Request Frame Generation UI recomposition", &fg_preset_b)) {
    npcmotion::dlss_fg::SetPresetB(fg_preset_b);
    g_part.WriteIniInt(L"DlssFgPresetB", fg_preset_b ? 1 : 0);
  }
  ImGui::SetItemTooltip(
      "Ask Frame Generation to interpolate the HUD separately. Requires compatible Streamline and DLSS-G.\n"
      "After changing this, toggle Frame Generation off then on. The driver can override the model.");
  bool fg_hdr_alpha = npcmotion::dlss_fg::hdr_ui_alpha();
  if (ImGui::Checkbox("Extract 8-bit HDR UI opacity", &fg_hdr_alpha)) {
    npcmotion::dlss_fg::SetHdrUiAlpha(fg_hdr_alpha);
    g_part.WriteIniInt(L"DlssFgHdrUiAlpha", fg_hdr_alpha ? 1 : 0);
  }
  ImGui::SetItemTooltip(
      "In HDR, tells Frame Generation how much of the scene each part of the HUD lets through, in 8 bits and as it\n"
      "mixes the two. Off: the game's 2 bits, with flicker in menus and the scene too strong behind their panels.");
  ImGui::EndDisabled();
  ImGui::TextWrapped("DLSS-FG: %s", npcmotion::dlss_fg::Status().c_str());

  if (g_reflection_failures != 0)
    ImGui::TextWrapped("Shaders whose bone registers could not be read: %zu (see ReShade.log)",
                       g_reflection_failures.load());

  if (ImGui::TreeNode("NPC Motion and DLSS diagnostics")) {
    uint64_t frames = 0;
    const Stats s = LastFrame(&frames);
    ImGui::Text("Last frame: %u skinned draws", s.draws);
    ImGui::Text("  %u not updated this frame (%s)", s.fixed, g_enabled ? "fixed" : "left stale, fix off");
    ImGui::Text("  %u updated, %u already without skinning motion", s.updated, s.same);
    if (s.unresolved != 0) ImGui::Text("  %u could not be looked up", s.unresolved);
    size_t pipelines;
    {
      std::shared_lock lock(g_pipelines_mutex);
      pipelines = g_skin_pipelines.size();
    }
    ImGui::Text("Skinned pipelines with previous bones: %zu", pipelines);
    if (npcmotion::dlss_probe::enabled()) {
      ImGui::TextWrapped("DLSS hooks: %s", npcmotion::dlss_probe::Status().c_str());
      if (npcmotion::dlss_probe::logging() && ImGui::Button("Log the next 120 DLSS evaluations"))
        npcmotion::dlss_probe::Arm(120);

      int guide = npcmotion::rr::guide_view();
      if (ImGui::Combo(
              "Show a guide (development)", &guide,
              "Off\0Diffuse albedo\0Specular albedo\0Normals\0Roughness\0Transparency\0Subsurface\0Colour in\0Blurs\0"))
        npcmotion::rr::SetGuideView(guide);
    }
    ImGui::TreePop();
  }
}

void Initialize() {
  const fs::path& dir = g_part.folder;
  g_enabled = g_part.ReadIniInt(L"Enabled", 1) != 0;
  g_toggle_key = g_part.ReadIniInt(L"ToggleKey", VK_F7);
  g_log_stats = g_part.ReadIniInt(L"LogStats", 0) != 0;
  g_animation_budget = g_part.ReadIniInt(L"AnimationBudget", 1);
  g_interpolated_characters = g_part.ReadIniInt(L"InterpolatedCharacters", 64);
  g_jitter_phases = g_part.ReadIniInt(L"JitterPhases", 32);
  g_jitter_key = g_part.ReadIniInt(L"JitterKey", VK_F5);
  g_pre_exposure_key = g_part.ReadIniInt(L"PreExposureKey", VK_F4);
  g_extra_mip_bias = g_part.ReadIniFloat(L"ExtraMipBias", 0.0f);  // 0: the game's bias
  g_mip_bias_key = g_part.ReadIniInt(L"MipBiasKey", VK_END);
  g_balanced_step = g_part.ReadIniInt(L"BalancedStep", 1) != 0;
  npcmotion::dlss_fg::SetLogger(RrLog);
  npcmotion::dlss_fg::SetDispatchHooks(BeginUiAlphaDispatch, EndUiAlphaDispatch);
  npcmotion::dlss_fg::Initialize(g_part.ReadIniInt(L"DlssFgPresetB", 1) != 0,
                                 g_part.ReadIniInt(L"DlssFgHdrUiAlpha", 1) != 0,
                                 g_part.ReadIniInt(L"DlssFgLog", 0) != 0);
  const bool probe = g_part.ReadIniInt(L"DlssProbe", 0) != 0;
  npcmotion::rr::SetTrace(probe);
  const bool pre_exposure = g_part.ReadIniInt(L"DlssPreExposure", 1) != 0;
  // 1 on, 0 off, -1 (the default) on while Ray Tracing's lighting is, which is noise without it (OnPresent). In the
  // combined add-on the parts' links are filled before any part loads, but Ray Tracing reads its settings after this:
  // on until the first present where it is loaded, for what it asks meanwhile (whether this has it switched off).
  const int rr_setting = g_part.ReadIniInt(L"RayReconstruction", -1);
  const bool ray_reconstruction = rr_setting > 0 || (rr_setting < 0 && RayTracingLoaded());
  g_rr_auto = rr_setting < 0;
  g_rr_key = g_part.ReadIniInt(L"RayReconstructionKey", 0);
  g_rr_guide_key = g_part.ReadIniInt(L"RayReconstructionGuideKey", 0);
  npcmotion::rr::SetLogger(RrLog);
  npcmotion::rr::SetGuideView(g_part.ReadIniInt(L"RayReconstructionGuide", 0));
  npcmotion::rr::SetKeepView(g_part.ReadIniInt(L"RayReconstructionKeepView", 1) != 0);
  npcmotion::rr::SetTransparencyGuide(g_part.ReadIniInt(L"RayReconstructionTransparencyGuide", 1) != 0);
  npcmotion::rr::SetSubsurfaceGuide(g_part.ReadIniInt(L"RayReconstructionSubsurfaceGuide", 1) != 0);
  npcmotion::rr::SetBlurGuide(g_part.ReadIniInt(L"RayReconstructionBlurGuide", 1) != 0);
  npcmotion::rr::SetMotionBlurAfter(g_part.ReadIniInt(L"RayReconstructionMotionBlurAfter", 1) != 0);
  g_rr_transparency_key = g_part.ReadIniInt(L"RayReconstructionTransparencyGuideKey", 0);
  {
    std::string preset;
    for (const wchar_t c : g_part.ReadIniString(L"RayReconstructionPreset", L"Auto")) preset += static_cast<char>(c);
    npcmotion::rr::SetPreset(npcmotion::rr::PresetFromText(preset));
  }
  npcmotion::rr::SetWanted(ray_reconstruction);
  npcmotion::dlss_probe::SetSrPreset(g_part.ReadIniInt(L"SuperResolutionPreset", dlss_models::kAuto));
  if (probe || pre_exposure || rr_setting != 0 || g_rr_key != 0 || npcmotion::dlss_probe::SrPreset() != 0) {
    g_probe_key = probe ? g_part.ReadIniInt(L"DlssProbeKey", 117) : 0;  // F6
    npcmotion::dlss_probe::Initialize(probe ? dir / "FF7RebirthNpcMotion_dlss.log" : fs::path(), pre_exposure);
  }
  // What our parts ask of the game's shaders, kept from one game start to the next (common/dxc.hpp).
  if (const std::string kept = ff7r::KeepAnswers(g_part.files); !kept.empty())
    g_part.Log(reshade::log::level::info, kept);
  // The Vegetation and Hair Fix ships the same dxcompiler.dll; before its 0.3.0 it was called the Vegetation Fix, and
  // before 0.2.0 the Hair Fix.
  const fs::path dll_dirs[] = {g_part.files, dir / "FF7RebirthNpcMotion", dir / "FF7RebirthVegetationAndHairFix",
                               dir / "FF7RebirthVegetationFix", dir / "FF7RebirthHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error))
    g_part.Log(reshade::log::level::info,
               "Using " + g_reflection.path().string() + (g_enabled ? "; fix on." : "; fix off."));
  else g_part.Log(reshade::log::level::error, "Not working: " + g_reflection_error);
}

void Load(HMODULE) {
  Initialize();
  ff7r::Layouts::RegisterEvents();
  npcmotion::DescriptorMirror::RegisterEvents();
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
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
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
  npcmotion::DescriptorMirror::UnregisterEvents();
  ff7r::Layouts::UnregisterEvents();
}

// Puts back what was changed in the game's memory, so that a later load finds the game's own values (PartsMain).
void Unloaded(bool process_ending) {
  if (process_ending) return;
  npcmotion::rr::Shutdown();
  npcmotion::dlss_fg::Shutdown();
  npcmotion::dlss_probe::Shutdown();
  RestoreBiasStores();
  RestoreMenuSteps();
  if (g_size_held.exchange(false)) g_most_size[1] = g_most_size[0];
  RestoreGameValues();
}

// In the combined add-on, Ray Tracing's calls for the camera cuts (dlss_probe.cpp) come here directly.
void Link() {
  ff7r::links::DynamicFg().fn = &FF7NM_DynamicFg;
  ff7r::links::AdaptiveFg().fn = &FF7NM_AdaptiveFg;
  ff7r::links::CameraCuts().fn = &FF7NM_CameraCuts;
  ff7r::links::InCameraCut().fn = &FF7NM_InCameraCut;
  ff7r::links::TestCut().fn = &FF7NM_TestCut;
  ff7r::links::MeshViews().fn = &FF7NM_MeshViews;
  ff7r::links::RayReconstructionRuns().fn = &FF7NM_RayReconstructionRuns;
  ff7r::links::RayReconstructionWhyNot().fn = &FF7NM_RayReconstructionWhyNot;
}

}  // namespace

constinit const ff7r::PartEntry ff7r::parts::kNpcMotion{.part = &g_part,
                                                        .title = "NPC Motion",
                                                        .load = Load,
                                                        .unload = Unload,
                                                        .unloaded = Unloaded,
                                                        .overlay = OnOverlay,
                                                        .link = Link};
