// FF7 Rebirth Ray Tracing, stage 1 probe build 2 (docs/plan.md, "Stage 1 design"). Logs in ReShade.log, every
// LogSeconds, what the scene capture relies on and only the running game can tell:
// - the device's ray tracing and mesh shader tiers and the video memory budget and usage;
// - the game's pipelines found by the resource names in their DXIL (bit-shift search, dxil_names.hpp): the
//   environment's mesh shaders, its culling, LOD and meshlet passes, skinned and GPU-scene vertex shaders, and how
//   often each runs per frame;
// - per kind, the descriptor tables bound at its dispatches (the root parameter holding its bindless arrays), and
//   whether they stay the same from one window to the next: our GPU passes will read the game's data through them;
// - the root signature layouts of those passes, once;
// - skinned pipelines found by NPC Motion's plain byte search against the bit-shift search;
// - what the probe's own callbacks cost. There is no descriptor mirror (1.2-2.5 ms a frame in probe build 1).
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
#include <set>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "descriptors.hpp"
#include "dxil_names.hpp"
#include "shader_reflection.hpp"

using namespace reshade::api;

namespace {

namespace fs = std::filesystem;

ff7rt::ShaderReflection g_reflection;
std::string g_reflection_error;
fs::path g_ini_path;
double g_log_seconds = 10.0;

void Log(reshade::log::level level, const std::string& message) {
  reshade::log::message(level, ("FF7 Rebirth Ray Tracing: " + message).c_str());
}

int ReadIniInt(const wchar_t* key, int fallback) {
  return static_cast<int>(GetPrivateProfileIntW(L"FF7RebirthRayTracing", key, fallback, g_ini_path.c_str()));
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

std::atomic<uint64_t> g_callback_ticks{0};

struct Timer {
  Timer() : start(Now()) {}
  ~Timer() { g_callback_ticks.fetch_add(Now() - start, std::memory_order_relaxed); }
  uint64_t start;
};

// ---------------------------------------------------------------------------------------------
// Pipelines

enum class Kind : uint8_t { none, environment_mesh, cull_pass, lod_pass, meshlet_pass, skinned, gpu_scene, count };
constexpr int kKinds = static_cast<int>(Kind::count);

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::environment_mesh: return "environment mesh";
    case Kind::cull_pass: return "culling pass";
    case Kind::lod_pass: return "LOD pass";
    case Kind::meshlet_pass: return "meshlet pass";
    case Kind::skinned: return "skinned";
    case Kind::gpu_scene: return "GPU scene";
    default: return "other";
  }
}

// The array whose root parameter (descriptor table) a kind's dispatches are followed by, and the second name the
// reflection is asked for alongside it.
struct Probe {
  const char* array;
  const char* other;
  shader_stage stage;
};

Probe ProbeOf(Kind kind) {
  switch (kind) {
    case Kind::environment_mesh: return {"MeshletsSRVs", "ControlPointsSRVs", shader_stage::mesh};
    case Kind::cull_pass: return {"MeshInfosSRVs", "ControlPointsSRVs", shader_stage::compute};
    case Kind::lod_pass: return {"MeshletLODHierarchyNodesSRVs", "ControlPointsSRVs", shader_stage::compute};
    case Kind::meshlet_pass: return {"MeshletGroupIndicesSRVs", "CullDataSRVs", shader_stage::compute};
    default: return {nullptr, nullptr, shader_stage::vertex};
  }
}

struct PipelineInfo {
  Kind kind = Kind::none;
  bool has_binding = false;
  ff7rt::Binding binding;  // the probed array's register
};

std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;
std::atomic<uint32_t> g_known[kKinds];
std::atomic<uint32_t> g_reflection_failures{0};
std::atomic<uint32_t> g_skinned_plain{0};  // skinned vertex shaders NPC Motion's plain byte search finds
std::atomic<uint32_t> g_skinned_names{0};  // ... and the bit-shift search

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

Kind Classify(pipeline_subobject_type type, const shader_desc& s) {
  const auto has = [&](const char* name) { return ff7rt::ContainsName(s.code, s.code_size, name); };
  switch (type) {
    case pipeline_subobject_type::mesh_shader:
      return has("MeshletsSRVs") && has("ControlPointsSRVs") ? Kind::environment_mesh : Kind::none;
    case pipeline_subobject_type::compute_shader:
      if (has("MeshletLODHierarchyNodesSRVs")) return Kind::lod_pass;
      if (has("MeshletGroupIndicesSRVs") && has("CullDataSRVs")) return Kind::meshlet_pass;
      if (has("CurrentMeshMipIndicesSRVs") && has("MeshInfosSRVs")) return Kind::cull_pass;
      return Kind::none;
    case pipeline_subobject_type::vertex_shader: {
      const bool names = has("PreviousBoneMatrices");
      if (names) {
        ++g_skinned_names;
        if (ff7rt::ContainsBytes(s.code, s.code_size, "PreviousBoneMatrices")) ++g_skinned_plain;
        return Kind::skinned;
      }
      return has("View_PrimitiveSceneData") ? Kind::gpu_scene : Kind::none;
    }
    default:
      return Kind::none;
  }
}

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline) {
  const Timer timer;
  PipelineInfo info;
  for (uint32_t i = 0; i < count && info.kind == Kind::none; ++i) {
    const shader_desc* s = Shader(subobjects[i]);
    if (s == nullptr) continue;
    info.kind = Classify(subobjects[i].type, *s);
    if (info.kind == Kind::none) continue;
    const Probe probe = ProbeOf(info.kind);
    if (probe.array != nullptr) {
      ff7rt::Binding unused;
      info.has_binding = g_reflection.FindPair(s->code, s->code_size, probe.array, probe.other, &info.binding, &unused);
      if (!info.has_binding) ++g_reflection_failures;
    }
  }
  if (info.kind == Kind::none) return;
  ++g_known[static_cast<int>(info.kind)];
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines[pipeline.handle] = info;
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines.erase(pipeline.handle);
}

// ---------------------------------------------------------------------------------------------
// Command lists: Direct3D 12 has one pipeline state slot, but separate graphics and compute root arguments

struct Bound {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
};

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  PipelineInfo current;
  Bound graphics;
  Bound compute;
};

void OnInitCommandList(command_list* cmd_list) { cmd_list->create_private_data<CommandListData>(); }
void OnDestroyCommandList(command_list* cmd_list) { cmd_list->destroy_private_data<CommandListData>(); }

void OnResetCommandList(command_list* cmd_list) {
  if (auto* data = cmd_list->get_private_data<CommandListData>()) *data = CommandListData{};
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage, pipeline pipeline) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  std::shared_lock lock(g_pipelines_mutex);
  const auto it = g_pipelines.find(pipeline.handle);
  data->current = it != g_pipelines.end() ? it->second : PipelineInfo{};
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  Bound& bound = (stages & shader_stage::compute) != 0 ? data->compute : data->graphics;
  if (bound.layout != layout) {
    bound.layout = layout;
    bound.tables.clear();
  }
  if (bound.tables.size() < first + count) bound.tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) bound.tables[first + i] = tables[i];
}

// ---------------------------------------------------------------------------------------------
// Per-window counters and the tables seen at each kind's dispatches

std::atomic<uint64_t> g_frames{0};
std::atomic<uint64_t> g_runs[kKinds];
std::atomic<uint64_t> g_unlocated[kKinds];

std::mutex g_tables_mutex;
std::set<uint64_t> g_tables[kKinds];           // this window
std::set<uint64_t> g_previous_tables[kKinds];  // the last window
std::unordered_set<uint64_t> g_described_layouts;
std::vector<std::string> g_layout_notes;

void Note(Kind kind, command_list* cmd_list, const CommandListData& data) {
  ++g_runs[static_cast<int>(kind)];
  if (!data.current.has_binding) return;
  const Probe probe = ProbeOf(kind);
  const Bound& bound = probe.stage == shader_stage::compute ? data.compute : data.graphics;
  const auto* descriptors = cmd_list->get_device()->get_private_data<ff7rt::Descriptors>();
  ff7rt::Descriptors::Slot slot;
  if (descriptors == nullptr || !descriptors->LocateShaderResource(bound.layout, bound.tables, probe.stage,
                                                                   data.current.binding.reg,
                                                                   data.current.binding.space, &slot)) {
    ++g_unlocated[static_cast<int>(kind)];
    return;
  }
  std::lock_guard lock(g_tables_mutex);
  g_tables[static_cast<int>(kind)].insert(bound.tables[slot.param].handle);
  if (g_described_layouts.insert(bound.layout.handle).second) {
    char head[160];
    snprintf(head, sizeof(head), "%s: %s (t%u space%u) in root parameter %u, binding %u of %s", KindName(kind),
             probe.array, data.current.binding.reg, data.current.binding.space, slot.param, slot.binding,
             descriptors->Describe(bound.layout).c_str());
    g_layout_notes.push_back(head);
  }
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  const Timer timer;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  const Kind kind = data->current.kind;
  if (kind == Kind::environment_mesh && (type == indirect_command::dispatch_mesh || type == indirect_command::unknown))
    Note(kind, cmd_list, *data);
  else if ((kind == Kind::cull_pass || kind == Kind::lod_pass || kind == Kind::meshlet_pass) &&
           (type == indirect_command::dispatch || type == indirect_command::unknown))
    Note(kind, cmd_list, *data);
  return false;
}

bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  const Timer timer;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  const Kind kind = data->current.kind;
  if (kind == Kind::cull_pass || kind == Kind::lod_pass || kind == Kind::meshlet_pass) Note(kind, cmd_list, *data);
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data != nullptr && (data->current.kind == Kind::skinned || data->current.kind == Kind::gpu_scene))
    ++g_runs[static_cast<int>(data->current.kind)];
  return false;
}

// ---------------------------------------------------------------------------------------------
// Device: ray tracing tier, mesh shaders, video memory

IDXGIAdapter3* g_adapter = nullptr;

void OnInitDevice(device* dev) {
  if (dev->get_api() != device_api::d3d12) return;
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  std::string text;
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    text += "ray tracing tier " + std::to_string(options5.RaytracingTier / 10) + "." +
            std::to_string(options5.RaytracingTier % 10);
  D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7))))
    text += ", mesh shader tier " + std::to_string(options7.MeshShaderTier / 10) + "." +
            std::to_string(options7.MeshShaderTier % 10);
  wchar_t system_dir[MAX_PATH];
  GetSystemDirectoryW(system_dir, MAX_PATH);
  if (g_adapter == nullptr) {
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
  Log(reshade::log::level::info, "Device: " + text + ".");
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
// The log line, once per window

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  static uint64_t window_start = Now();
  static uint64_t last_frames = 0;
  static uint64_t last_runs[kKinds] = {};
  static uint64_t last_unlocated[kKinds] = {};
  static uint64_t last_callback_ticks = 0;
  static const double frequency = Frequency();
  const uint64_t frames = ++g_frames;
  const uint64_t now = Now();
  const double seconds = (now - window_start) / frequency;
  if (seconds < g_log_seconds) return;
  const double n = static_cast<double>(frames - last_frames);
  char line[512];
  snprintf(line, sizeof(line), "%.0f frames in %.1f s. Per frame:", n, seconds);
  std::string text = line;
  std::lock_guard lock(g_tables_mutex);
  for (int k = 1; k < kKinds; ++k) {
    const uint64_t runs = g_runs[k].load(), unlocated = g_unlocated[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u pipelines", KindName(static_cast<Kind>(k)), (runs - last_runs[k]) / n,
             g_known[k].load());
    text += line;
    if (ProbeOf(static_cast<Kind>(k)).array != nullptr) {
      size_t kept = 0;
      for (uint64_t t : g_tables[k]) kept += g_previous_tables[k].count(t);
      snprintf(line, sizeof(line), "; %zu tables, %zu of them also last window; %.1f unlocated",
               g_tables[k].size(), kept, (unlocated - last_unlocated[k]) / n);
      text += line;
      g_previous_tables[k] = std::move(g_tables[k]);
      g_tables[k].clear();
    }
    text += ")";
    last_runs[k] = runs;
    last_unlocated[k] = unlocated;
  }
  const uint64_t ticks = g_callback_ticks.load();
  snprintf(line, sizeof(line), ". Skinned shaders: %u by name, %u of them by NPC Motion's byte search.",
           g_skinned_names.load(), g_skinned_plain.load());
  text += line;
  snprintf(line, sizeof(line), " This add-on's callbacks: %.1f us a frame. ", 1e6 * (ticks - last_callback_ticks) / frequency / n);
  text += line;
  text += VideoMemory() + ".";
  if (g_reflection_failures != 0) text += " Reflection failures: " + std::to_string(g_reflection_failures.load()) + ".";
  Log(reshade::log::level::info, text);
  for (const std::string& note : g_layout_notes) Log(reshade::log::level::info, "Layout: " + note);
  g_layout_notes.clear();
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
  // NPC Motion and the Vegetation and Hair Fix ship dxcompiler.dll in their folders.
  const fs::path dll_dirs[] = {dir / "FF7RebirthRayTracing", dir / "FF7RebirthNpcMotion",
                               dir / "FF7RebirthVegetationAndHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error))
    Log(reshade::log::level::info, "Probe build 2 loaded; using " + g_reflection.path().string() + ".");
  else
    Log(reshade::log::level::error, "No shader reflection: " + g_reflection_error);
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      Initialize(module);
      ff7rt::Descriptors::RegisterEvents(false);  // layouts only: no descriptor mirror
      reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
      reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
      reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
      reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
      reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
      ff7rt::Descriptors::UnregisterEvents();
      reshade::unregister_addon(module);
      if (g_adapter != nullptr) g_adapter->Release();
      break;
  }
  return TRUE;
}
