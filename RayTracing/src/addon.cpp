// FF7 Rebirth Ray Tracing, stage 1 probe build (docs/plan.md, "Stage 1 design"). Before the scene capture is written,
// this build logs in ReShade.log what it will rely on and what can only be measured in the running game:
// - the device's ray tracing and mesh shader tiers and the video memory budget and usage;
// - the game's pipelines found by the resource names in their DXIL: the environment's mesh shaders (MeshletsSRVs,
//   ControlPointsSRVs), its LOD and culling passes, skinned and GPU-scene vertex shaders; how often each runs;
// - at an environment mesh dispatch, the buffers behind its bindless arrays (one element per rendering group), and
//   how often those arrays change between logging windows (streaming);
// - what the descriptor mirror costs (NPC Motion's, copied here; both add-ons run one).
// SPDX-License-Identifier: MIT

#include <reshade.hpp>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "descriptors.hpp"
#include "shader_reflection.hpp"

using namespace reshade::api;

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kMaxGroups = 256;  // rendering groups: the game's arrays are indexed by an 8-bit group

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

// ---------------------------------------------------------------------------------------------
// Pipelines, recognised by resource names (they are in the DXIL metadata, so a byte search rules most shaders out
// before the reflection runs)

enum class Kind : uint8_t { none, environment_mesh, lod_pass, cull_pass, skinned, gpu_scene, count };

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::environment_mesh: return "environment mesh";
    case Kind::lod_pass: return "LOD pass";
    case Kind::cull_pass: return "culling pass";
    case Kind::skinned: return "skinned";
    case Kind::gpu_scene: return "GPU scene";
    default: return "other";
  }
}

struct EnvRegisters {
  ff7rt::Binding meshlets;
  ff7rt::Binding positions;
  ff7rt::Binding control_points;
};

struct PipelineInfo {
  Kind kind = Kind::none;
  EnvRegisters env;
};

std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;
std::atomic<uint32_t> g_known[static_cast<int>(Kind::count)];
std::atomic<uint32_t> g_reflection_failures{0};

bool Contains(const void* data, size_t size, const char* text) {
  const size_t length = strlen(text);
  const auto* bytes = static_cast<const char*>(data);
  for (size_t i = 0; i + length <= size; ++i)
    if (bytes[i] == text[0] && memcmp(bytes + i, text, length) == 0) return true;
  return false;
}

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline) {
  PipelineInfo info;
  for (uint32_t i = 0; i < count && info.kind == Kind::none; ++i) {
    const shader_desc* s = Shader(subobjects[i]);
    if (s == nullptr) continue;
    switch (subobjects[i].type) {
      case pipeline_subobject_type::mesh_shader:
        if (Contains(s->code, s->code_size, "MeshletsSRVs") && Contains(s->code, s->code_size, "ControlPointsSRVs")) {
          ff7rt::Binding unused;
          if (g_reflection.FindPair(s->code, s->code_size, "MeshletsSRVs", "PositionsSRVs", &info.env.meshlets,
                                    &info.env.positions) &&
              g_reflection.FindPair(s->code, s->code_size, "ControlPointsSRVs", "MeshletsSRVs",
                                    &info.env.control_points, &unused))
            info.kind = Kind::environment_mesh;
          else
            ++g_reflection_failures;
        }
        break;
      case pipeline_subobject_type::compute_shader:
        if (Contains(s->code, s->code_size, "MeshletLODHierarchyNodesSRVs"))
          info.kind = Kind::lod_pass;
        else if (Contains(s->code, s->code_size, "CurrentMeshMipIndicesSRVs") &&
                 Contains(s->code, s->code_size, "MeshInfosSRVs"))
          info.kind = Kind::cull_pass;
        break;
      case pipeline_subobject_type::vertex_shader:
        if (Contains(s->code, s->code_size, "PreviousBoneMatrices"))
          info.kind = Kind::skinned;
        else if (Contains(s->code, s->code_size, "View_PrimitiveSceneData"))
          info.kind = Kind::gpu_scene;
        break;
      default:
        break;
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
// Command lists: the bound pipelines and descriptor tables (graphics and compute separately, as in Direct3D 12)

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  PipelineInfo graphics;
  Kind compute = Kind::none;
  pipeline_layout graphics_layout = {0};
  std::vector<descriptor_table> graphics_tables;
};

void OnInitCommandList(command_list* cmd_list) { cmd_list->create_private_data<CommandListData>(); }
void OnDestroyCommandList(command_list* cmd_list) { cmd_list->destroy_private_data<CommandListData>(); }

void OnResetCommandList(command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  *data = CommandListData{};
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  PipelineInfo info;
  {
    std::shared_lock lock(g_pipelines_mutex);
    if (const auto it = g_pipelines.find(pipeline.handle); it != g_pipelines.end()) info = it->second;
  }
  if ((stages & pipeline_stage::compute_shader) != 0)
    data->compute = info.kind;
  else
    data->graphics = info;
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  if ((stages & shader_stage::compute) != 0) return;  // only the graphics tables are read (mesh dispatches)
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  if (data->graphics_layout != layout) {
    data->graphics_layout = layout;
    data->graphics_tables.clear();
  }
  if (data->graphics_tables.size() < first + count) data->graphics_tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) data->graphics_tables[first + i] = tables[i];
}

// ---------------------------------------------------------------------------------------------
// Counters per logging window, and one sample of the environment's arrays per window

std::atomic<uint64_t> g_frames{0};
std::atomic<uint64_t> g_runs[static_cast<int>(Kind::count)];
std::atomic<uint64_t> g_callback_ticks{0};
std::atomic<bool> g_sample_wanted{true};

struct GroupBuffers {
  uint64_t meshlets = 0;  // resource handles (0 = no view)
  uint64_t positions = 0;
  uint64_t control_points = 0;
  uint64_t meshlets_size = 0;
  uint64_t positions_size = 0;
  uint64_t control_points_size = 0;
};

std::mutex g_sample_mutex;
std::vector<GroupBuffers> g_sample;           // this window's sample
std::vector<GroupBuffers> g_previous_sample;  // the previous window's, for the change count
std::string g_sample_note;
std::unordered_map<uint64_t, uint32_t> g_meshlet_tables;  // descriptor table handles seen at the arrays this window

struct Timer {
  Timer() : start(Now()) {}
  ~Timer() { g_callback_ticks.fetch_add(Now() - start, std::memory_order_relaxed); }
  uint64_t start;
};

uint64_t ResolveArrayElement(device* dev, const ff7rt::Descriptors& descriptors, descriptor_table table,
                             uint32_t binding, uint32_t element, uint64_t* size) {
  descriptor_heap heap = {0};
  uint32_t offset = 0;
  dev->get_descriptor_heap_offset(table, binding, element, &heap, &offset);
  const resource_view view = descriptors.View(heap, offset);
  if (view.handle == 0) return 0;
  const resource res = dev->get_resource_from_view(view);
  if (res.handle == 0) return 0;
  *size = dev->get_resource_desc(res).buffer.size;
  return res.handle;
}

void SampleEnvironment(command_list* cmd_list, const CommandListData& data) {
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  ff7rt::Descriptors::Slot meshlets, positions, control_points;
  const auto locate = [&](const ff7rt::Binding& b, ff7rt::Descriptors::Slot* slot) {
    return descriptors->LocateShaderResource(data.graphics_layout, data.graphics_tables, shader_stage::mesh, b.reg,
                                             b.space, slot);
  };
  if (!locate(data.graphics.env.meshlets, &meshlets) || !locate(data.graphics.env.positions, &positions) ||
      !locate(data.graphics.env.control_points, &control_points)) {
    std::lock_guard lock(g_sample_mutex);
    g_sample_note = "the arrays' registers are in no bound table (" + descriptors->Describe(data.graphics_layout) + ")";
    return;
  }
  std::vector<GroupBuffers> groups;
  uint32_t empty_run = 0;
  for (uint32_t g = 0; g < kMaxGroups && empty_run < 8; ++g) {
    GroupBuffers b;
    b.meshlets = ResolveArrayElement(dev, *descriptors, data.graphics_tables[meshlets.param], meshlets.binding, g,
                                     &b.meshlets_size);
    b.positions = ResolveArrayElement(dev, *descriptors, data.graphics_tables[positions.param], positions.binding, g,
                                      &b.positions_size);
    b.control_points = ResolveArrayElement(dev, *descriptors, data.graphics_tables[control_points.param],
                                           control_points.binding, g, &b.control_points_size);
    empty_run = (b.meshlets == 0 && b.positions == 0 && b.control_points == 0) ? empty_run + 1 : 0;
    groups.push_back(b);
  }
  while (!groups.empty() && groups.back().meshlets == 0 && groups.back().positions == 0) groups.pop_back();
  std::lock_guard lock(g_sample_mutex);
  g_sample = std::move(groups);
  g_sample_note.clear();
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  const Timer timer;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  if ((type == indirect_command::dispatch_mesh || type == indirect_command::unknown) &&
      data->graphics.kind == Kind::environment_mesh) {
    ++g_runs[static_cast<int>(Kind::environment_mesh)];
    const auto* descriptors = cmd_list->get_device()->get_private_data<ff7rt::Descriptors>();
    ff7rt::Descriptors::Slot slot;
    if (descriptors != nullptr &&
        descriptors->LocateShaderResource(data->graphics_layout, data->graphics_tables, shader_stage::mesh,
                                          data->graphics.env.meshlets.reg, data->graphics.env.meshlets.space, &slot)) {
      std::lock_guard lock(g_sample_mutex);
      ++g_meshlet_tables[data->graphics_tables[slot.param].handle];
    }
    if (g_sample_wanted.exchange(false)) SampleEnvironment(cmd_list, *data);
  } else if (type == indirect_command::dispatch || type == indirect_command::unknown) {
    if (data->compute == Kind::lod_pass || data->compute == Kind::cull_pass) ++g_runs[static_cast<int>(data->compute)];
  }
  return false;
}

bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data != nullptr && (data->compute == Kind::lod_pass || data->compute == Kind::cull_pass))
    ++g_runs[static_cast<int>(data->compute)];
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data != nullptr && (data->graphics.kind == Kind::skinned || data->graphics.kind == Kind::gpu_scene))
    ++g_runs[static_cast<int>(data->graphics.kind)];
  return false;
}

// ---------------------------------------------------------------------------------------------
// Device: ray tracing tier, mesh shaders, video memory

IDXGIAdapter3* g_adapter = nullptr;

void OnInitDevice(device* dev) {
  if (dev->get_api() != device_api::d3d12) return;
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  std::string text;
  ID3D12Device5* device5 = nullptr;
  if (SUCCEEDED(native->QueryInterface(IID_PPV_ARGS(&device5)))) {
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
    text += "ray tracing tier " + std::to_string(options5.RaytracingTier / 10) + "." +
            std::to_string(options5.RaytracingTier % 10);
    device5->Release();
  } else {
    text += "no ID3D12Device5 (no ray tracing)";
  }
  D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7))))
    text += ", mesh shader tier " + std::to_string(options7.MeshShaderTier / 10) + "." +
            std::to_string(options7.MeshShaderTier % 10);
  // The adapter, through the system's dxgi.dll (the game folder's dxgi.dll is ReShade).
  wchar_t system_dir[MAX_PATH];
  GetSystemDirectoryW(system_dir, MAX_PATH);
  if (HMODULE dxgi = LoadLibraryW((fs::path(system_dir) / L"dxgi.dll").c_str())) {
    using CreateFactory = HRESULT(WINAPI*)(UINT, REFIID, void**);
    auto create = reinterpret_cast<CreateFactory>(GetProcAddress(dxgi, "CreateDXGIFactory2"));
    IDXGIFactory4* factory = nullptr;
    if (create != nullptr && SUCCEEDED(create(0, IID_PPV_ARGS(&factory)))) {
      if (SUCCEEDED(factory->EnumAdapterByLuid(native->GetAdapterLuid(), IID_PPV_ARGS(&g_adapter)))) {
        DXGI_ADAPTER_DESC1 desc = {};
        g_adapter->GetDesc1(&desc);
        char name[128] = {};
        WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr);
        text += ", adapter " + std::string(name) + ", " +
                std::to_string(desc.DedicatedVideoMemory / (1024 * 1024)) + " MB dedicated";
      }
      factory->Release();
    }
  }
  Log(reshade::log::level::info, "Device: " + text + ".");
}

std::string VideoMemory() {
  if (g_adapter == nullptr) return "video memory unknown";
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (FAILED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return "video memory unknown";
  char text[160];
  snprintf(text, sizeof(text), "video memory: budget %llu MB, in use %llu MB (all processes' share of this one)",
           static_cast<unsigned long long>(info.Budget >> 20), static_cast<unsigned long long>(info.CurrentUsage >> 20));
  return text;
}

// ---------------------------------------------------------------------------------------------
// The log line, once per window

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  static uint64_t window_start = Now();
  static uint64_t last_frames = 0;
  static uint64_t last_runs[static_cast<int>(Kind::count)] = {};
  static uint64_t last_callback_ticks = 0;
  static ff7rt::Descriptors::Cost last_cost = {};
  static const double frequency = Frequency();
  const uint64_t frames = ++g_frames;
  const uint64_t now = Now();
  const double seconds = (now - window_start) / frequency;
  if (seconds < g_log_seconds) return;
  const double n = static_cast<double>(frames - last_frames);
  char line[1024];
  std::string text;
  snprintf(line, sizeof(line), "%.0f frames in %.1f s. Per frame:", n, seconds);
  text += line;
  for (int k = 1; k < static_cast<int>(Kind::count); ++k) {
    const uint64_t runs = g_runs[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u pipelines)", KindName(static_cast<Kind>(k)), (runs - last_runs[k]) / n,
             g_known[k].load());
    text += line;
    last_runs[k] = runs;
  }
  const ff7rt::Descriptors::Cost cost = ff7rt::Descriptors::cost();
  const uint64_t callback_ticks = g_callback_ticks.load();
  snprintf(line, sizeof(line),
           ". Descriptor mirror: %.0f calls, %.0f descriptors, %.1f us; this add-on's dispatch callbacks %.1f us.",
           (cost.calls - last_cost.calls) / n, (cost.descriptors - last_cost.descriptors) / n,
           1e6 * (cost.ticks - last_cost.ticks) / frequency / n, 1e6 * (callback_ticks - last_callback_ticks) / frequency / n);
  text += line;
  last_cost = cost;
  last_callback_ticks = callback_ticks;
  {
    std::lock_guard lock(g_sample_mutex);
    snprintf(line, sizeof(line), " Environment arrays: %zu table(s) at the dispatches", g_meshlet_tables.size());
    text += line;
    g_meshlet_tables.clear();
    if (!g_sample_note.empty()) {
      text += "; " + g_sample_note;
    } else if (!g_sample.empty()) {
      uint32_t used = 0, changed = 0;
      uint64_t meshlets = 0, positions = 0, control_points = 0;
      for (size_t g = 0; g < g_sample.size(); ++g) {
        const GroupBuffers& b = g_sample[g];
        if (b.positions != 0) ++used;
        meshlets += b.meshlets_size;
        positions += b.positions_size;
        control_points += b.control_points_size;
        const bool was = g < g_previous_sample.size();
        if (was && (g_previous_sample[g].positions != b.positions || g_previous_sample[g].meshlets != b.meshlets)) ++changed;
      }
      snprintf(line, sizeof(line),
               "; sampled %zu elements, %u with buffers (meshlets %.1f MB, positions %.1f MB, control points %.1f MB "
               "in all), %u changed since the last sample",
               g_sample.size(), used, meshlets / 1048576.0, positions / 1048576.0, control_points / 1048576.0, changed);
      text += line;
      std::string sizes = ". Positions MB per element:";
      for (size_t g = 0; g < g_sample.size() && g < 48; ++g) {
        snprintf(line, sizeof(line), " %zu:%.1f", g, g_sample[g].positions_size / 1048576.0);
        sizes += line;
      }
      text += sizes;
      g_previous_sample = g_sample;
    } else {
      text += "; no environment mesh dispatch sampled";
    }
  }
  text += ". " + VideoMemory() + ".";
  if (g_reflection_failures != 0) text += " Reflection failures: " + std::to_string(g_reflection_failures.load()) + ".";
  Log(reshade::log::level::info, text);
  window_start = now;
  last_frames = frames;
  g_sample_wanted = true;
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
    Log(reshade::log::level::info, "Probe build loaded; using " + g_reflection.path().string() + ".");
  else
    Log(reshade::log::level::error, "No shader reflection: " + g_reflection_error);
}

}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      Initialize(module);
      ff7rt::Descriptors::RegisterEvents();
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
