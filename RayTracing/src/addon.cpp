// FF7 Rebirth Ray Tracing, stage 1 probe build 4 (docs/plan.md, "Stage 1 design"). Logs in ReShade.log, every
// LogSeconds, what the scene capture relies on and only the running game can tell:
// - the device's ray tracing tier and the video memory budget and usage;
// - the game's pipelines found by the resource names in their DXIL (bit-shift search, dxil_names.hpp): the
//   environment's mesh shaders, its culling, LOD and meshlet passes, skinned and GPU-scene vertex shaders, and how
//   often each runs per frame;
// - the GPU read test (read_test.hpp): once per window, at a base pass environment mesh dispatch (env_variant.hpp)
//   its tables, root constant buffers and descriptor heap are kept, and when the game closes that command list (the
//   close_command_list event comes just before Close) our compute pass reads that dispatch's meshlets through them and
//   reports a vertex count and the world-space bounding box one window later. Nothing of the game's is recorded
//   after it in that list, so there is no game state to put back;
// - what the probe's own callbacks cost.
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

#include "descriptors.hpp"
#include "dxil_names.hpp"
#include "env_variant.hpp"
#include "read_test.hpp"
#include "shader_reflection.hpp"

using namespace reshade::api;

namespace {

namespace fs = std::filesystem;

ff7rt::ShaderReflection g_reflection;
std::string g_reflection_error;
fs::path g_ini_path;
double g_log_seconds = 10.0;
bool g_read_test_enabled = true;
UINT g_srv_increment = 0;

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

struct PipelineInfo {
  Kind kind = Kind::none;
};

std::shared_mutex g_pipelines_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;
std::atomic<uint32_t> g_known[kKinds];

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

Kind Classify(pipeline_subobject_type type, const shader_desc& s) {
  const auto has = [&](const char* name) { return ff7rt::ContainsName(s.code, s.code_size, name); };
  switch (type) {
    case pipeline_subobject_type::mesh_shader:
      return has("MeshletsSRVs") && has("ControlPointsSRVs") && has("PositionsSRVs") &&
                     has("UniqueVertexIndicesSRVs") && has("BatchedMeshletsSRV")
                 ? Kind::environment_mesh
                 : Kind::none;
    case pipeline_subobject_type::compute_shader:
      if (has("MeshletLODHierarchyNodesSRVs")) return Kind::lod_pass;
      if (has("MeshletGroupIndicesSRVs") && has("CullDataSRVs")) return Kind::meshlet_pass;
      if (has("CurrentMeshMipIndicesSRVs") && has("MeshInfosSRVs")) return Kind::cull_pass;
      return Kind::none;
    case pipeline_subobject_type::vertex_shader:
      if (has("PreviousBoneMatrices")) return Kind::skinned;
      return has("View_PrimitiveSceneData") ? Kind::gpu_scene : Kind::none;
    default:
      return Kind::none;
  }
}

// The environment mesh pipelines whose shader binds what the read test reads (env_variant.hpp: the base pass
// variant), with their registers. The prepass and shadow variants bind other buffers at t1, b1 and b2.
std::unordered_map<uint64_t, ff7rt::EnvRegisters> g_env_registers;  // under g_pipelines_mutex
std::atomic<uint32_t> g_env_compatible{0};
std::atomic<uint32_t> g_env_incompatible{0};

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline) {
  const Timer timer;
  PipelineInfo info;
  ff7rt::EnvRegisters regs;
  bool has_regs = false;
  for (uint32_t i = 0; i < count && info.kind == Kind::none; ++i) {
    const shader_desc* s = Shader(subobjects[i]);
    if (s == nullptr) continue;
    info.kind = Classify(subobjects[i].type, *s);
    if (info.kind == Kind::environment_mesh) {
      std::string why;
      has_regs = ff7rt::ReadTestCompatible(g_reflection, s->code, s->code_size, &regs, &why);
      ++(has_regs ? g_env_compatible : g_env_incompatible);
    }
  }
  if (info.kind == Kind::none) return;
  ++g_known[static_cast<int>(info.kind)];
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines[pipeline.handle] = info;
  if (has_regs) g_env_registers[pipeline.handle] = regs;
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines.erase(pipeline.handle);
  g_env_registers.erase(pipeline.handle);
}

// ---------------------------------------------------------------------------------------------
// Command lists: the current pipeline (Direct3D 12 has one slot) and the graphics root arguments (tables and root
// constant buffers), which the read test takes from an environment mesh dispatch.

struct RootBuffer {
  descriptor_type type = descriptor_type::sampler;  // sampler = not set
  buffer_range range = {};
};

struct Bound {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
  std::vector<RootBuffer> buffers;

  void Use(pipeline_layout l) {
    if (layout == l) return;
    layout = l;
    tables.clear();
    buffers.clear();
  }
};

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  PipelineInfo current;
  uint64_t current_pipeline = 0;
  Bound graphics;
  bool pending = false;  // a read test to record when this command list is closed
  uint64_t pending_window = 0;
  ID3D12DescriptorHeap* pending_heap = nullptr;
  ff7rt::read_test::Inputs pending_inputs;
};

void OnInitCommandList(command_list* cmd_list) { cmd_list->create_private_data<CommandListData>(); }
void OnDestroyCommandList(command_list* cmd_list) { cmd_list->destroy_private_data<CommandListData>(); }

void OnResetCommandList(command_list* cmd_list) {
  if (auto* data = cmd_list->get_private_data<CommandListData>()) *data = CommandListData{};
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage, pipeline pipeline) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  data->current_pipeline = pipeline.handle;
  std::shared_lock lock(g_pipelines_mutex);
  const auto it = g_pipelines.find(pipeline.handle);
  data->current = it != g_pipelines.end() ? it->second : PipelineInfo{};
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  if ((stages & shader_stage::compute) != 0) return;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return;
  data->graphics.Use(layout);
  if (data->graphics.tables.size() < first + count) data->graphics.tables.resize(first + count);
  for (uint32_t i = 0; i < count; ++i) data->graphics.tables[first + i] = tables[i];
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  if ((stages & shader_stage::compute) != 0) return;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || update.count == 0 || update.descriptors == nullptr) return;
  data->graphics.Use(layout);
  if (data->graphics.buffers.size() <= param) data->graphics.buffers.resize(param + 1);
  if (update.type == descriptor_type::constant_buffer)
    data->graphics.buffers[param] = {update.type, static_cast<const buffer_range*>(update.descriptors)[0]};
  else
    data->graphics.buffers[param] = {};
}

D3D12_GPU_VIRTUAL_ADDRESS Address(const buffer_range& range) {
  if (range.buffer.handle == 0) return 0;
  return reinterpret_cast<ID3D12Resource*>(range.buffer.handle)->GetGPUVirtualAddress() + range.offset;
}

ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle) {
  descriptor_heap heap = {0};
  dev->get_descriptor_heap_offset(descriptor_table{gpu_handle}, 0, 0, &heap, nullptr);
  return reinterpret_cast<ID3D12DescriptorHeap*>(heap.handle);
}

// ---------------------------------------------------------------------------------------------
// Per-window counters, and the read test

std::atomic<uint64_t> g_frames{0};
std::atomic<uint64_t> g_window{1};  // the current logging window's number
std::atomic<uint64_t> g_runs[kKinds];
std::atomic<bool> g_test_wanted{true};
std::atomic<uint64_t> g_tests_recorded{0};
std::atomic<uint64_t> g_tests_armed{0};
std::mutex g_note_mutex;
std::string g_test_note;  // why the test did not run this window, if it did not

void SetNote(const std::string& note) {
  std::lock_guard lock(g_note_mutex);
  g_test_note = note;
}

bool LocateTable(const ff7rt::Descriptors& descriptors, const Bound& bound, const ff7rt::Binding& b, uint64_t* handle) {
  ff7rt::Descriptors::Slot slot;
  if (!descriptors.LocateShaderResource(bound.layout, bound.tables, shader_stage::mesh, b.reg, b.space, &slot))
    return false;
  *handle = bound.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
  return true;
}

bool LocateRootCbv(const ff7rt::Descriptors& descriptors, const Bound& bound, uint32_t reg,
                   D3D12_GPU_VIRTUAL_ADDRESS* address) {
  uint32_t param = 0;
  if (!descriptors.LocateRootConstantBuffer(bound.layout, shader_stage::mesh, reg, 0, &param) ||
      param >= bound.buffers.size() || bound.buffers[param].type != descriptor_type::constant_buffer)
    return false;
  *address = Address(bound.buffers[param].range);
  return *address != 0;
}

// At a base pass environment mesh dispatch: keep the read test's inputs for this command list's close.
void PrepareReadTest(command_list* cmd_list, CommandListData& data) {
  if (!g_read_test_enabled || data.pending || !ff7rt::read_test::ready() || !g_test_wanted.load()) return;
  device* dev = cmd_list->get_device();
  const auto* descriptors = dev->get_private_data<ff7rt::Descriptors>();
  if (descriptors == nullptr) return;
  ff7rt::EnvRegisters regs;
  {
    std::shared_lock lock(g_pipelines_mutex);
    const auto it = g_env_registers.find(data.current_pipeline);
    if (it == g_env_registers.end()) return;  // not the base pass variant (env_variant.hpp)
    regs = it->second;
  }
  ff7rt::read_test::Inputs in;
  const Bound& g = data.graphics;
  uint64_t offset0 = 0, instance_count = 0;
  if (!LocateTable(*descriptors, g, regs.batched, &in.space0) ||
      !LocateTable(*descriptors, g, regs.offset0, &offset0) ||
      !LocateTable(*descriptors, g, regs.instance_count, &instance_count) ||
      !LocateTable(*descriptors, g, regs.control_points, &in.control_points) ||
      !LocateTable(*descriptors, g, regs.meshlets, &in.meshlets) ||
      !LocateTable(*descriptors, g, regs.unique_vertex_indices, &in.unique_vertex_indices) ||
      !LocateTable(*descriptors, g, regs.positions, &in.positions)) {
    SetNote("an array's table was not found at the dispatch (" + descriptors->Describe(g.layout) + ")");
    return;
  }
  // Our space-0 range reads t0-t2 as three consecutive descriptors from t0's.
  if (offset0 != in.space0 + g_srv_increment || instance_count != in.space0 + 2ull * g_srv_increment) {
    SetNote("t0-t2 are not consecutive descriptors in the game's table");
    return;
  }
  if (!LocateRootCbv(*descriptors, g, 0, &in.globals) || !LocateRootCbv(*descriptors, g, 1, &in.view) ||
      !LocateRootCbv(*descriptors, g, 2, &in.groups)) {
    SetNote("a root constant buffer b0-b2 was not found at the dispatch (" + descriptors->Describe(g.layout) + ")");
    return;
  }
  ID3D12DescriptorHeap* const heap = HeapOf(dev, in.space0);
  const uint64_t tables[] = {in.control_points, in.meshlets, in.unique_vertex_indices, in.positions};
  for (const uint64_t t : tables)
    if (heap == nullptr || HeapOf(dev, t) != heap) {
      SetNote("the tables are not all in one descriptor heap");
      return;
    }
  data.pending = true;
  data.pending_window = g_window.load();
  data.pending_heap = heap;
  data.pending_inputs = in;
  ++g_tests_armed;
}

// Just before the game closes the command list: record the test. The tables' heap is bound again in case the game
// changed heaps after the dispatch; nothing of the game's follows in this list, so nothing needs putting back.
void OnCloseCommandList(command_list* cmd_list) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr || !data->pending) return;
  data->pending = false;
  if (!g_test_wanted.exchange(false)) return;  // another command list took this window's test
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  ID3D12DescriptorHeap* heaps[] = {data->pending_heap};
  list->SetDescriptorHeaps(1, heaps);
  ff7rt::read_test::Record(list, data->pending_inputs, data->pending_window);
  ++g_tests_recorded;
  SetNote({});
}

bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  const Timer timer;
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  const Kind kind = data->current.kind;
  if (kind == Kind::environment_mesh && (type == indirect_command::dispatch_mesh || type == indirect_command::unknown)) {
    ++g_runs[static_cast<int>(kind)];
    PrepareReadTest(cmd_list, *data);
  } else if ((kind == Kind::cull_pass || kind == Kind::lod_pass || kind == Kind::meshlet_pass) &&
             (type == indirect_command::dispatch || type == indirect_command::unknown)) {
    ++g_runs[static_cast<int>(kind)];
  }
  return false;
}

bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data == nullptr) return false;
  const Kind kind = data->current.kind;
  if (kind == Kind::cull_pass || kind == Kind::lod_pass || kind == Kind::meshlet_pass) ++g_runs[static_cast<int>(kind)];
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  auto* data = cmd_list->get_private_data<CommandListData>();
  if (data != nullptr && (data->current.kind == Kind::skinned || data->current.kind == Kind::gpu_scene))
    ++g_runs[static_cast<int>(data->current.kind)];
  return false;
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
  if (g_read_test_enabled && !ff7rt::read_test::ready()) {
    std::string error;
    if (ff7rt::read_test::Initialize(native, &error))
      text += "; read test ready";
    else
      text += "; read test not available: " + error;
  }
  Log(reshade::log::level::info, "Device: " + text + ".");
}

void OnDestroyDevice(device*) { ff7rt::read_test::Shutdown(); }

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
// The log lines, once per window

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  static uint64_t window_start = Now();
  static uint64_t last_frames = 0;
  static uint64_t last_runs[kKinds] = {};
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
  for (int k = 1; k < kKinds; ++k) {
    const uint64_t runs = g_runs[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", KindName(static_cast<Kind>(k)), (runs - last_runs[k]) / n,
             g_known[k].load());
    text += line;
    last_runs[k] = runs;
  }
  const uint64_t ticks = g_callback_ticks.load();
  snprintf(line, sizeof(line), ". This add-on's callbacks: %.1f us a frame. ",
           1e6 * (ticks - last_callback_ticks) / frequency / n);
  text += line;
  text += VideoMemory() + ". Environment pipelines the read test can use: " + std::to_string(g_env_compatible.load()) +
          " of " + std::to_string(g_env_compatible.load() + g_env_incompatible.load()) + ".";
  Log(reshade::log::level::info, text);
  // The read test recorded in the window before this one (the GPU is long done with it).
  if (g_read_test_enabled) {
    const uint64_t window = g_window.load();
    std::string note;
    {
      std::lock_guard lock(g_note_mutex);
      note = g_test_note;
    }
    Log(reshade::log::level::info, "Window " + std::to_string(window - 1) + " " +
                                       ff7rt::read_test::Read(window - 1) + " (armed " +
                                       std::to_string(g_tests_armed.load()) + ", recorded " +
                                       std::to_string(g_tests_recorded.load()) + (note.empty() ? "" : "; " + note) +
                                       ").");
  }
  window_start = now;
  last_frames = frames;
  last_callback_ticks = ticks;
  ++g_window;
  g_test_wanted = true;
}

void Initialize(HMODULE module) {
  wchar_t path[MAX_PATH];
  GetModuleFileNameW(module, path, MAX_PATH);
  const fs::path dir = fs::path(path).parent_path();
  g_ini_path = dir / "FF7RebirthRayTracing.ini";
  g_log_seconds = std::max(1, ReadIniInt(L"LogSeconds", 10));
  g_read_test_enabled = ReadIniInt(L"ReadTest", 1) != 0;
  // NPC Motion and the Vegetation and Hair Fix ship dxcompiler.dll in their folders.
  const fs::path dll_dirs[] = {dir / "FF7RebirthRayTracing", dir / "FF7RebirthNpcMotion",
                               dir / "FF7RebirthVegetationAndHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error))
    Log(reshade::log::level::info, std::string("Probe build 4 loaded; read test ") +
                                       (g_read_test_enabled ? "on" : "off") + "; using " +
                                       g_reflection.path().string() + ".");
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
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
      reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
      reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
      reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
      reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
      reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
      reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
      reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
      reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
      reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
      reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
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
