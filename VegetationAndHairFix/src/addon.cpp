// FF7 Rebirth Vegetation and Hair Fix
// ReShade add-on that removes the dithered (screen-door) opacity on foliage, hair and other masked
// materials by patching the game's pixel shaders as their pipelines are created. Characters and
// scenery have separate settings; characters get soft edges, the thin parts of hair and fur blended
// over the scene (soft_edges.*). Called FF7 Rebirth Hair Fix before 0.2.0 and FF7 Rebirth Vegetation Fix before
// 0.3.0.
// SPDX-License-Identifier: MIT

#include <windows.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <reshade.hpp>
#include <shared_mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "common/addon.hpp"
#include "common/crc32.hpp"
#include "common/layouts.hpp"
#include "common/links.hpp"
#include "common/pipeline_recipe.hpp"
#include "common/recent.hpp"
#include "dxil_patcher.hpp"
#include "soft_edges.hpp"

using namespace reshade::api;

namespace {

namespace fs = std::filesystem;
using ShaderCode = std::shared_ptr<const std::vector<uint8_t>>;

// Bump whenever the patcher's output changes so stale cache entries are ignored.
constexpr int kPatcherVersion = 2;

// Characters (Unreal's GPU-skinned meshes: hair, fur, clothing) and scenery (everything else) have
// separate settings.
enum Group { kCharacters, kScenery, kGroupCount };
constexpr const char* kGroupNames[kGroupCount] = {"character", "scenery"};
constexpr const char* kThresholdKeys[kGroupCount] = {"Threshold", "SceneryThreshold"};
constexpr const char* kDitherKeys[kGroupCount] = {"DitherStrength", "SceneryDitherStrength"};
// Threshold 0.40 for both by default (the user's pick from play, 2026-11-07): with soft edges, character parts more
// opaque than that are drawn solid; scenery gets a clean alpha test. With soft edges off, characters keep dithering.
constexpr vegfix::PatchOptions kDefaults[kGroupCount] = {{0.4f, 1.0f}, {0.4f, 0.0f}};

struct PipelineInfo {
  uint64_t serial = 0;  // distinguishes a pipeline from a later one that reuses the same handle
  device* dev = nullptr;
  uint32_t ps_hash = 0;
  uint32_t rt_count = 0;
  format rt_formats[8] = {};
  format ds_format = format::unknown;
  bool blend0 = false;
  bool depth_write = false;
  bool depth_test = false;
};

struct Config {
  bool enabled = true;
  vegfix::PatchOptions groups[kGroupCount] = {kDefaults[kCharacters], kDefaults[kScenery]};
  // Soft edges for characters: the threshold above draws the solid core, and the fainter parts are blended over the
  // scene after lighting instead of being cut away (see soft_edges.hlsl).
  bool soft_edges = true;
  int soft_key = 0;  // virtual-key code that toggles soft edges (with Shift: cycles the debug views), 0 = none
  bool dump_shaders = false;
  int toggle_key = 0;  // virtual-key code, 0 = none
  int reload_key = 0;
  int trace_key = 0;
};

Config g_config;  // edited by the overlay (render thread only)
// The add-on's folder of files (cache\, shaders\, dump\, traces\): Win64\FF7RebirthVegetationAndHairFix, or
// Win64\FF7RebirthMods in the combined add-on (Part::files).
fs::path g_data_dir;

std::atomic<bool> g_active{true};
const wchar_t* g_old_version_loaded = nullptr;  // the add-on file of a former name that is installed too

// Patch options in effect, per group. Changing a group's options re-patches its dithered pipelines
// on the worker.
std::mutex g_options_mutex;
vegfix::PatchOptions g_options[kGroupCount];
uint64_t g_options_generation[kGroupCount] = {};
std::atomic<int64_t> g_options_apply_at_ms{0};  // debounced slider changes

// Patching.
vegfix::DxilPatcher* g_patcher = nullptr;  // intentionally leaked: never FreeLibrary from DllMain
std::once_flag g_patcher_once;
std::string g_patcher_error;
std::atomic<bool> g_patcher_failed{false};  // set after g_patcher_error is written

std::mutex g_patch_mutex;
std::unordered_map<uint32_t, ShaderCode> g_overrides;             // loose shaders\0xHASH.cso files
std::unordered_map<uint32_t, ShaderCode> g_patched[kGroupCount];  // for each group's current options
std::unordered_set<uint32_t> g_dithered;                          // shader hashes known to need patching
std::unordered_set<uint32_t> g_unpatchable;                       // not dithered, or failed to patch
std::ofstream g_cache_index;
std::atomic<size_t> g_patch_failures{0};
std::atomic<size_t> g_shaders_checked{0};

// Pipelines.
struct Source {
  device* dev;
  uint64_t serial;
  uint32_t ps_hash;
  Group group;
  std::shared_ptr<ff7r::PipelineRecipe> recipe;
  const void* original_code;  // the game's pixel shader, owned by the recipe
  size_t original_size;
};
std::shared_mutex g_pipeline_mutex;
std::unordered_map<uint64_t, PipelineInfo> g_pipelines;  // every graphics pipeline with a pixel shader
std::unordered_map<uint64_t, Source> g_sources;   // pipelines with a dithered pixel shader, for (re)building clones
std::unordered_map<uint64_t, pipeline> g_clones;  // original pipeline -> patched clone
uint64_t g_next_serial = 1;
std::atomic<size_t> g_source_count[kGroupCount];
std::atomic<size_t> g_clone_count{0};
std::atomic<size_t> g_clone_failures{0};

// Replaced clones may still be referenced by command lists in flight, so they are destroyed some presents later rather
// than immediately. (Presents, not frames: with frame generation ReShade's present comes for every shown frame, up to
// six for one the game renders, and at any point of the next one's recording. BeginFrame tells the game's frames.)
struct RetiredPipeline {
  device* dev;
  pipeline handle;
  uint64_t present;
};
constexpr uint64_t kRetirePresents = 32;
std::mutex g_retired_mutex;
std::vector<RetiredPipeline> g_retired;
std::atomic<uint64_t> g_presents{0};
// The present count at NPC Motion's last call to FF7VH_ColorBeforeSoftEdges (0: never): the composite takes a snapshot
// of the scene colour first while it asks (kRetirePresents presents).
std::atomic<uint64_t> g_snapshot_asked{0};

// Soft edges. Character pipelines of the G-buffer pass get layer pipelines: the same draw with the layers' variant of
// the pixel shader, into SoftEdges' layers. The hair is put together from them right after the fog pass.
constexpr const char* kFogResourceName = "FogStruct_IntegratedScatteringVolumeATexture";
std::atomic<bool> g_soft_active{true};  // the setting, flipped by the hotkey
// The pipeline that fills the layers, and the one for what the pipeline's own draw leaves visible (0: none).
using LayerPipelines = std::array<uint64_t, 2>;
std::unordered_map<uint32_t, ShaderCode> g_layer_shaders;        // the worker's alone, as is the next
std::unordered_set<uint32_t> g_layer_unusable;                   // shaders that have no layers' variant
std::unordered_map<uint64_t, LayerPipelines> g_layer_pipelines;  // by the original pipeline (g_pipeline_mutex)
// Where the fog pass's pixel shader finds the camera's jitter, this frame's and the last's: in the engine's View
// buffer. That draw's own View is the frame's that the blend after it belongs to; one read at another draw, on
// another thread, may be the next frame's. Unknown until the worker has looked into the shader.
struct FogView {
  ff7r::Binding view;
  uint32_t jitter = 0;  // View_TemporalAAJitter: byte offset
  bool known = false;
};
std::unordered_map<uint64_t, FogView> g_fog_pipelines;  // the fog pass (g_pipeline_mutex)
std::atomic<size_t> g_fog_count{0};
std::atomic<size_t> g_layer_count{0};
// What the three maps say of a pipeline, as each thread knows it. (Who changes one of them says so before letting go of
// the lock: Binds::Changed.)
struct Bound {
  uint64_t clone = 0;
  LayerPipelines layers = {};
  bool fog = false;
  FogView fog_view;
};
using Binds = ff7r::Recent<struct PipelineMaps, Bound>;
std::atomic<size_t> g_layer_failures{0};
vegfix::SoftEdges* g_soft = nullptr;  // created with the device
std::string g_soft_error;
std::atomic<uint64_t> g_layers_depth{0};  // the depth texture hair was last drawn against: the main view's
// The hair draws and the blends so far, and the last frame's (BeginFrame) for the overlay.
std::atomic<uint32_t> g_layer_draws{0}, g_layer_draws_shown{0};
std::atomic<uint32_t> g_composites{0}, g_composites_shown{0};
// Blends left out because the fog draw's command list had no compute root signature to put back after the blend's
// passes, since the last line about frames without a blend (CountFrame); and the blends made with the scene
// colour in another state than a render target's, with the last such state.
// The motion written beside the hair (the G-buffer pass's seventh target), and the state the game leaves it in once it
// is drawn. (Not the render-target state: barriers are recorded on other threads, ahead of the blend, and that one is
// the next frame's. Taking it for this frame's dropped the kept light in one frame of eight, 2026-12-27.)
std::atomic<uint64_t> g_layers_velocity{0};
std::atomic<uint32_t> g_velocity_state{0};
std::atomic<uint32_t> g_kept{0}, g_unkept{0};  // blends with the light kept from the frame before, and without
std::atomic<uint32_t> g_no_velocity{0}, g_velocity_odd_state{0};  // of those without: no texture; its last state
std::atomic<uint32_t> g_velocity_changes{0};                      // times the motion's texture was another
// The scene colour whose blend waits for what the game draws see-through (0: none), how many did and how many of those
// were finished.
std::atomic<uint64_t> g_unfinished{0};
std::atomic<uint32_t> g_waited{0}, g_finished{0};
std::atomic<bool> g_soft_later{true};
std::atomic<bool> g_soft_jitter{true};   // SoftEdgesJitter=0 (development): the kept light ignores the jitter
std::atomic<uint32_t> g_jitter_read{0};  // blends that knew the camera's jitter, since the last reload
// Why the latest did not, for the log.
enum class JitterMiss : uint32_t { kNone, kOff, kShader, kRegister, kUnbound, kUnmapped, kRange };
constexpr const char* kJitterMisses[] = {"",
                                         "switched off",
                                         "the fog shader not looked into",
                                         "View in no root parameter",
                                         "View not bound",
                                         "View not readable",
                                         "out of range"};
std::atomic<JitterMiss> g_jitter_miss{JitterMiss::kNone};
std::atomic<uint32_t> g_blends_moved{0}, g_blend_moved_state{0};
std::atomic<uint32_t> g_soft_debug{0};
std::atomic<int> g_soft_shader{0};  // SoftEdgesShader at the last ReloadKey: 1 in use, -1 not usable
std::atomic<float> g_soft_tune[vegfix::SoftEdges::Settings::kTunes] = {1.0f, 0.001f, 32.0f, 0.78f,
                                                                       24.0f};  // SoftEdges::Settings::tune
std::atomic<uint64_t> g_layers_drawn{0};  // the present count at the last hair draw
// The largest G-buffer pass with hair draws since the last present: the layers follow the main view's size.
std::atomic<uint64_t> g_largest{0};  // width << 32 | height
uint32_t g_presents_smaller = 0;

// Background worker. Analysing and patching shaders and compiling the patched pipelines happens
// here, never on the game's own threads, so the game's pipeline creation is not slowed down.
struct Job {
  device* dev;
  uint64_t pipeline;
  uint64_t serial;
  uint32_t ps_hash;
  std::shared_ptr<ff7r::PipelineRecipe> recipe;
  const void* original_code;
  size_t original_size;
};
ff7r::BlobPool g_blob_pool;
std::mutex g_job_mutex;
std::condition_variable g_job_cv;
std::deque<Job> g_jobs;
std::thread* g_worker = nullptr;
bool g_worker_stop = false;
device* g_job_device = nullptr;  // the device of the job the worker is on, if any
std::atomic<size_t> g_queue_size{0};
std::atomic<int> g_device_count{0};

// The worker waits until the game has been presenting for a while, to stay out of the way of the
// game's own shader-cache setup during boot.
constexpr int64_t kWorkerStartDelayMs = 5000;
std::atomic<int64_t> g_first_present_ms{0};

// Shader dumping (developer).
std::mutex g_dump_mutex;
std::unordered_set<uint32_t> g_dumped;
std::atomic<size_t> g_dump_count{0};

// One-frame draw trace (developer), used to find out which shaders draw what.
enum class TraceState { kIdle, kArmed, kCapturing };
std::atomic<TraceState> g_trace_state{TraceState::kIdle};
std::mutex g_trace_mutex;
struct TraceEntry {
  uint32_t draws = 0;
  uint32_t first_seq = 0;
};
std::unordered_map<command_list*, uint64_t> g_trace_current;
std::unordered_map<uint64_t, TraceEntry> g_trace_entries;
uint32_t g_trace_seq = 0;
std::string g_last_trace_file;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

using ff7r::KeyPressed;
ff7r::Part g_part("VegetationAndHairFix");  // its log lines and settings

std::string HashName(uint32_t hash) {
  char buf[16];
  snprintf(buf, sizeof(buf), "0x%08X", hash);
  return buf;
}

// ---------------------------------------------------------------------------------------------
// Configuration

std::wstring Widen(const char* s) {
  return std::wstring(s, s + strlen(s));
}

std::wstring ReadIniString(const char* key, const wchar_t* fallback) {
  return g_part.ReadIniString(Widen(key).c_str(), fallback);
}

int ReadIniInt(const char* key, int fallback) {
  try {
    return std::stoi(ReadIniString(key, std::to_wstring(fallback).c_str()));
  } catch (...) {
    return fallback;
  }
}

float ReadIniFloat(const char* key, float fallback) {
  return g_part.ReadIniFloat(Widen(key).c_str(), fallback);
}

void WriteIni(const char* key, const std::wstring& value) {
  g_part.WriteIniString(Widen(key).c_str(), value.c_str());
}

bool HasIniKey(const char* key) {
  return !ReadIniString(key, L"").empty();
}

// The add-on was called FF7 Rebirth Hair Fix before 0.2.0 and FF7 Rebirth Vegetation Fix before 0.3.0. The settings
// of the newer former name found are taken over once.
void ImportOldSettings(const fs::path& dir) {
  if (HasIniKey("ImportedOldSettings")) return;
  const fs::path vegetation_ini = dir / "FF7RebirthVegetationFix.ini";
  const fs::path hair_ini = dir / "FF7RebirthHairFix.ini";
  const bool from_vegetation = fs::exists(vegetation_ini);
  if (!from_vegetation && !fs::exists(hair_ini)) return;
  const fs::path& old_ini = from_vegetation ? vegetation_ini : hair_ini;
  const wchar_t* old_section = from_vegetation ? L"VegetationFix" : L"HairFix";
  const auto read_old = [&](const char* key) {
    wchar_t value[64];
    GetPrivateProfileStringW(old_section, Widen(key).c_str(), L"", value, 64, old_ini.c_str());
    return std::wstring(value);
  };
  // Hair Fix 0.1.0 had no scenery settings; its one setting applied to everything.
  const bool split = !read_old("SceneryThreshold").empty();
  const std::pair<const char*, const char*> keys[] = {
      // {new key, old key}
      {"Enabled", "Enabled"},
      {"Threshold", "Threshold"},
      {"DitherStrength", "DitherStrength"},
      {"SceneryThreshold", split ? "SceneryThreshold" : "Threshold"},
      {"SceneryDitherStrength", split ? "SceneryDitherStrength" : "DitherStrength"},
      {"SoftEdges", "SoftEdges"},
      {"SoftEdgeSoftness", "SoftEdgeSoftness"},
      {"SoftEdgesKey", "SoftEdgesKey"},
      {"ToggleKey", "ToggleKey"},
      {"TraceKey", "TraceKey"},
      {"DumpShaders", "DumpShaders"}};
  for (const auto& [key, old_key] : keys)
    if (const std::wstring value = read_old(old_key); !value.empty()) WriteIni(key, value);
  WriteIni("ImportedOldSettings", L"1");
  g_part.Log(reshade::log::level::info,
             "Took over the settings in " + old_ini.filename().string() + " (this add-on's former name).");
}

void WriteIniFloat(const char* key, float value) {
  wchar_t buf[32];
  swprintf_s(buf, L"%.2f", value);
  WriteIni(key, buf);
}

// Options are stored rounded to 0.01 so the cache does not fill up with near-identical variants.
float Round2(float value) {
  return std::round(value * 100.0f) / 100.0f;
}

// The patch a group gets. With soft edges, characters keep the game's own dithered test: which of its layers a hair
// pixel shows, lit, is what the soft edges take the layers' light from.
vegfix::PatchOptions EffectiveOptions(int group) {
  vegfix::PatchOptions options = g_config.groups[group];
  if (group == kCharacters && g_config.soft_edges) return {0.5f, 1.0f};
  return options;
}

// What the overlay sets, and the views of the soft edges: read at the start and again at ReloadKey.
void LoadOptions() {
  for (int group = 0; group < kGroupCount; ++group) {
    const vegfix::PatchOptions& fallback = kDefaults[group];
    auto& options = g_config.groups[group];
    options.threshold = Round2(std::clamp(ReadIniFloat(kThresholdKeys[group], fallback.threshold), 0.05f, 0.95f));
    options.dither_strength =
        Round2(std::clamp(ReadIniFloat(kDitherKeys[group], fallback.dither_strength), 0.0f, 1.0f));
  }
  g_config.soft_edges = ReadIniInt("SoftEdges", 1) != 0;
  const std::wstring tune = ReadIniString("SoftEdgesTune", L"");
  if (float v[5]; swscanf_s(tune.c_str(), L"%f,%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3], &v[4]) == 5)
    for (int i = 0; i < 5; ++i) g_soft_tune[i] = v[i];
  g_soft_debug = static_cast<uint32_t>(std::clamp(ReadIniInt("SoftEdgesView", 0), 0, 3));
  g_soft_later = ReadIniInt("SoftEdgesLater", 1) != 0;
  g_soft_jitter = ReadIniInt("SoftEdgesJitter", 1) != 0;
}

void LoadConfig() {
  g_config.enabled = ReadIniInt("Enabled", 1) != 0;
  LoadOptions();
  g_config.reload_key = ReadIniInt("ReloadKey", 0);
  g_config.soft_key = ReadIniInt("SoftEdgesKey", 0);
  for (int group = 0; group < kGroupCount; ++group) g_options[group] = EffectiveOptions(group);
  g_soft_active = g_config.soft_edges;
  g_config.dump_shaders = ReadIniInt("DumpShaders", 0) != 0;
  g_config.toggle_key = ReadIniInt("ToggleKey", 0);
  g_config.trace_key = ReadIniInt("TraceKey", 0);
  g_active = g_config.enabled;
}

// ---------------------------------------------------------------------------------------------
// Patched shader lookup

ShaderCode ReadFile(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return nullptr;
  auto code =
      std::make_shared<std::vector<uint8_t>>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (code->empty()) return nullptr;
  return code;
}

void LoadOverrides() {
  std::error_code ec;
  const fs::path dir = g_data_dir / "shaders";
  if (!fs::is_directory(dir, ec)) return;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    uint32_t hash = 0;
    if (entry.path().extension() != ".cso" || sscanf_s(entry.path().stem().string().c_str(), "0x%8X", &hash) != 1)
      continue;
    if (auto code = ReadFile(entry.path())) g_overrides[hash] = std::move(code);
  }
}

// cache\v<N>\index.txt          shaders that need no patch (or could not be patched)
// cache\v<N>\t<T>_s<S>\0x*.cso  patched shaders, per option set
fs::path CacheRoot() {
  return g_data_dir / "cache" / ("v" + std::to_string(kPatcherVersion));
}

fs::path OptionsCacheDir(const vegfix::PatchOptions& options) {
  char key[48];
  snprintf(key, sizeof(key), "t%.2f_s%.2f", options.threshold, options.dither_strength);
  return CacheRoot() / key;
}

void OpenCache() {
  std::error_code ec;
  fs::create_directories(CacheRoot(), ec);
  const fs::path index_path = CacheRoot() / "index.txt";
  std::ifstream index(index_path);
  std::string line;
  while (std::getline(index, line)) {
    uint32_t hash = 0;
    if (sscanf_s(line.c_str(), "0x%8X", &hash) == 1) g_unpatchable.insert(hash);
  }
  g_cache_index.open(index_path, std::ios::app);
}

void InitPatcher() {
  g_patcher = new vegfix::DxilPatcher();
  const fs::path dll_dirs[] = {g_part.files, g_part.folder / "FF7RebirthVegetationAndHairFix"};
  if (!g_patcher->Initialize(dll_dirs, std::size(dll_dirs), &g_patcher_error)) {
    g_part.Log(reshade::log::level::error, "Shader patching disabled: " + g_patcher_error);
    g_patcher_failed = true;
    return;
  }
  g_part.Log(reshade::log::level::info,
             g_patcher->validating() ? "Patcher ready (validating with dxil.dll)." : "Patcher ready.");
}

// Returns the patched replacement for a pixel shader, or null if it should be left alone.
// Worker thread only.
ShaderCode GetPatchedShader(uint32_t hash, const void* code, size_t size, Group group,
                            const vegfix::PatchOptions& options, uint64_t generation) {
  {
    std::lock_guard lock(g_patch_mutex);
    if (auto it = g_overrides.find(hash); it != g_overrides.end()) return it->second;
    if (g_unpatchable.count(hash)) return nullptr;
    if (auto it = g_patched[group].find(hash); it != g_patched[group].end()) return it->second;
  }

  const fs::path cache_dir = OptionsCacheDir(options);
  const fs::path cache_file = cache_dir / (HashName(hash) + ".cso");
  ShaderCode patched = ReadFile(cache_file);
  const bool from_cache = patched != nullptr;
  if (!from_cache) {
    std::call_once(g_patcher_once, InitPatcher);
    if (!g_patcher->initialized()) return nullptr;

    vegfix::PatchStats stats;
    std::vector<uint8_t> out;
    std::string error;
    ++g_shaders_checked;
    switch (g_patcher->Patch(code, size, options, &out, &stats, &error)) {
      case vegfix::PatchResult::kPatched:
        patched = std::make_shared<std::vector<uint8_t>>(std::move(out));
        break;
      case vegfix::PatchResult::kNotApplicable:
        break;
      case vegfix::PatchResult::kFailed:
        ++g_patch_failures;
        g_part.Log(reshade::log::level::warning, "Could not patch pixel shader " + HashName(hash) + ": " + error);
        break;
    }
  }

  if (patched != nullptr && !from_cache) {
    std::error_code ec;
    fs::create_directories(cache_dir, ec);
    std::ofstream(cache_file, std::ios::binary).write(reinterpret_cast<const char*>(patched->data()), patched->size());
  }

  std::lock_guard lock(g_patch_mutex);
  if (patched == nullptr) {
    if (g_unpatchable.insert(hash).second) g_cache_index << HashName(hash) << "\n" << std::flush;
    return nullptr;
  }
  g_dithered.insert(hash);
  bool current = false;
  {
    std::lock_guard options_lock(g_options_mutex);
    current = generation == g_options_generation[group];
  }
  if (current) g_patched[group].emplace(hash, patched);
  return patched;
}

// The layers' variant of a dithered G-buffer pixel shader, or null. Worker thread only.
// cache\v<N>\layers<L>\0x*.cso
constexpr int kLayerVersion = 3;  // bump whenever the variant or the layers change

ShaderCode GetLayerShader(uint32_t hash, const void* code, size_t size) {
  using vegfix::SoftEdges;
  if (g_layer_unusable.count(hash)) return nullptr;
  if (auto it = g_layer_shaders.find(hash); it != g_layer_shaders.end()) return it->second;
  const fs::path cache_file = CacheRoot() / ("layers" + std::to_string(kLayerVersion)) / (HashName(hash) + ".cso");
  ShaderCode shader = ReadFile(cache_file);
  if (shader == nullptr) {
    std::call_once(g_patcher_once, InitPatcher);
    if (!g_patcher->initialized()) return nullptr;
    std::vector<vegfix::Layer> layers;
    for (uint32_t k = 0; k < SoftEdges::kLayers; ++k) layers.push_back({SoftEdges::kThresholds[k], 1u << k});
    std::vector<uint8_t> out;
    std::string error;
    const vegfix::PatchResult result = g_patcher->MakeLayers(code, size, layers, &out, &error);
    if (result != vegfix::PatchResult::kPatched) {
      if (result == vegfix::PatchResult::kFailed) ++g_layer_failures;
      g_part.Log(result == vegfix::PatchResult::kFailed ? reshade::log::level::warning : reshade::log::level::info,
                 "No soft edges for pixel shader " + HashName(hash) + ": " + error);
      g_layer_unusable.insert(hash);
      return nullptr;
    }
    shader = std::make_shared<std::vector<uint8_t>>(std::move(out));
    std::error_code ec;
    fs::create_directories(cache_file.parent_path(), ec);
    std::ofstream(cache_file, std::ios::binary)
        .write(reinterpret_cast<const char*>(shader->data()), static_cast<std::streamsize>(shader->size()));
  }
  g_layer_shaders.emplace(hash, shader);
  return shader;
}

// Characters are drawn with Unreal's GPU-skinned vertex factories, whose vertex shaders read the
// BoneMatrices buffer. Everything else is scenery: Square Enix's mesh-shader environment renderer
// (trees, rocks, buildings), static props and particles.
Group Classify(const ff7r::PipelineRecipe& recipe) {
  const shader_desc* vs = recipe.vertex_shader();
  if (vs != nullptr && vs->code != nullptr && vegfix::ContainsName(vs->code, vs->code_size, "BoneMatrices"))
    return kCharacters;
  return kScenery;
}

// ---------------------------------------------------------------------------------------------
// Developer tools: shader dump and draw trace

const char* FormatName(format f) {
  switch (f) {
    case format::unknown:
      return "-";
    case format::r8g8b8a8_unorm:
      return "rgba8";
    case format::r8g8b8a8_unorm_srgb:
      return "rgba8_srgb";
    case format::b8g8r8a8_unorm:
      return "bgra8";
    case format::b8g8r8a8_unorm_srgb:
      return "bgra8_srgb";
    case format::r10g10b10a2_unorm:
      return "rgb10a2";
    case format::r11g11b10_float:
      return "r11g11b10f";
    case format::r16g16b16a16_float:
      return "rgba16f";
    case format::r16g16_float:
      return "rg16f";
    case format::r16g16_unorm:
      return "rg16";
    case format::r16_float:
      return "r16f";
    case format::r32_float:
      return "r32f";
    case format::r8_unorm:
      return "r8";
    case format::r8g8_unorm:
      return "rg8";
    case format::r32g32_float:
      return "rg32f";
    case format::d32_float:
      return "d32";
    case format::d32_float_s8_uint:
      return "d32s8";
    case format::d24_unorm_s8_uint:
      return "d24s8";
    case format::d16_unorm:
      return "d16";
    default:
      return nullptr;
  }
}

std::string FormatString(format f) {
  if (const char* name = FormatName(f)) return name;
  return "fmt" + std::to_string(static_cast<uint32_t>(f));
}

std::string DescribePipeline(const PipelineInfo& info) {
  std::string rts;
  for (uint32_t i = 0; i < info.rt_count; ++i) rts += (i ? "|" : "") + FormatString(info.rt_formats[i]);
  if (rts.empty()) rts = "none";
  return rts + "," + FormatString(info.ds_format) + "," + (info.depth_test ? "1" : "0") + "," +
         (info.depth_write ? "1" : "0") + "," + (info.blend0 ? "1" : "0");
}

void DumpShader(uint32_t hash, const shader_desc& desc, const PipelineInfo& info) {
  std::lock_guard lock(g_dump_mutex);
  if (!g_dumped.insert(hash).second) return;

  std::error_code ec;
  const fs::path dir = g_data_dir / "dump";
  fs::create_directories(dir, ec);
  const fs::path file = dir / (HashName(hash) + ".ps.cso");
  if (!fs::exists(file, ec)) {
    std::ofstream out(file, std::ios::binary);
    out.write(static_cast<const char*>(desc.code), static_cast<std::streamsize>(desc.code_size));
  }
  std::ofstream csv(dir / "pipelines.csv", std::ios::app);
  csv << HashName(hash) << "," << DescribePipeline(info) << "\n";
  ++g_dump_count;
}

void CountTraceDraw(command_list* cmd_list) {
  if (g_trace_state.load(std::memory_order_relaxed) != TraceState::kCapturing) return;
  std::lock_guard lock(g_trace_mutex);
  auto current = g_trace_current.find(cmd_list);
  if (current == g_trace_current.end()) return;
  auto& entry = g_trace_entries[current->second];
  if (entry.draws++ == 0) entry.first_seq = g_trace_seq++;
}

void WriteTrace() {
  struct Row {
    uint32_t seq;
    uint32_t draws;
    PipelineInfo info;
    bool known;
    bool cloned;
    const char* group;
  };
  std::vector<Row> rows;
  {
    std::lock_guard trace_lock(g_trace_mutex);
    std::shared_lock pipeline_lock(g_pipeline_mutex);
    for (const auto& [handle, entry] : g_trace_entries) {
      Row row{entry.first_seq, entry.draws, {}, false, g_clones.count(handle) != 0, "-"};
      if (auto it = g_pipelines.find(handle); it != g_pipelines.end()) {
        row.info = it->second;
        row.known = true;
      }
      if (auto it = g_sources.find(handle); it != g_sources.end()) row.group = kGroupNames[it->second.group];
      rows.push_back(row);
    }
    g_trace_entries.clear();
    g_trace_current.clear();
    g_trace_seq = 0;
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.seq < b.seq; });

  std::error_code ec;
  const fs::path dir = g_data_dir / "traces";
  fs::create_directories(dir, ec);
  SYSTEMTIME t;
  GetLocalTime(&t);
  char name[64];
  snprintf(name, sizeof(name), "trace_%04d%02d%02d_%02d%02d%02d.csv", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
           t.wSecond);
  std::ofstream out(dir / name);
  out << "order,ps_hash,draws,rts,ds_format,depth_test,depth_write,blend0,patched,group\n";
  for (const auto& row : rows) {
    out << row.seq << "," << (row.known ? HashName(row.info.ps_hash) : std::string("none")) << "," << row.draws << ","
        << (row.known ? DescribePipeline(row.info) : std::string("?,?,?,?,?")) << "," << (row.cloned ? 1 : 0) << ","
        << row.group << "\n";
  }
  g_last_trace_file = name;
  g_part.Log(reshade::log::level::info, "Wrote draw trace " + (dir / name).string());
}

// ---------------------------------------------------------------------------------------------
// Worker

void RetirePipeline(device* dev, pipeline handle) {
  std::lock_guard lock(g_retired_mutex);
  g_retired.push_back({dev, handle, g_presents.load()});
}

// Destroys the retired clones old enough to be out of use, or all of them; of every device, or only of `only`.
void DestroyRetiredPipelines(bool all, device* only = nullptr) {
  std::vector<RetiredPipeline> expired;
  {
    std::lock_guard lock(g_retired_mutex);
    const uint64_t present = g_presents.load();
    auto keep = std::partition(g_retired.begin(), g_retired.end(), [&](const RetiredPipeline& r) {
      return (only != nullptr && r.dev != only) || (!all && present < r.present + kRetirePresents);
    });
    expired.assign(keep, g_retired.end());
    g_retired.erase(keep, g_retired.end());
  }
  for (const auto& r : expired) r.dev->destroy_pipeline(r.handle);
}

void EnqueueJob(Job job) {
  {
    std::lock_guard lock(g_job_mutex);
    g_jobs.push_back(std::move(job));
    g_queue_size = g_jobs.size();
  }
  g_job_cv.notify_one();
}

void DestroyLayers(device* dev, const LayerPipelines& pipelines) {
  for (const uint64_t handle : pipelines)
    if (handle != 0) dev->destroy_pipeline({handle});
}

// The layer pipelines of a character pipeline in the G-buffer pass: the same draw with the layers' variant of its pixel
// shader into two targets (SoftEdges):
//   the layers         a sample each, nearest first by a depth buffer of their own (reversed Z), which it writes
//   the visible hair   the fragment at the scene's finished depth: the one the game's draw leaves visible
// The draw's ID comes in as the blend factor (SoftEdges::DrawId) into the second target's alpha, so that a layer takes
// its light from its own draw's pixels alone. All 0 if the shader has no such variant.
LayerPipelines CreateLayerPipelines(const Job& job) {
  LayerPipelines pipelines = {};
  const ShaderCode code = GetLayerShader(job.ps_hash, job.original_code, job.original_size);
  if (code == nullptr) return pipelines;
  for (const bool visible : {false, true}) {
    ff7r::PipelineRecipe recipe;
    if (!recipe.CopyFrom(job.recipe->layout(), job.recipe->count(), job.recipe->data(), g_blob_pool)) break;
    recipe.pixel_shader()->code = code->data();
    recipe.pixel_shader()->code_size = code->size();
    const format targets[vegfix::SoftEdges::kTargets] = {format::r8g8b8a8_unorm_srgb, format::r8g8b8a8_unorm};
    recipe.Set(pipeline_subobject_type::render_target_formats, targets, vegfix::SoftEdges::kTargets);
    blend_desc blend;
    blend.blend_enable[1] = true;
    blend.source_color_blend_factor[1] = blend_factor::one;
    blend.dest_color_blend_factor[1] = blend_factor::zero;
    blend.source_alpha_blend_factor[1] = blend_factor::constant_alpha;
    blend.dest_alpha_blend_factor[1] = blend_factor::zero;
    recipe.Set(pipeline_subobject_type::blend_state, &blend, 1);
    depth_stencil_desc depth;
    depth.depth_enable = true;
    depth.depth_write_mask = !visible;
    depth.depth_func = visible ? compare_op::equal : compare_op::greater;
    depth.stencil_enable = false;
    recipe.Set(pipeline_subobject_type::depth_stencil_state, &depth, 1);
    if (!visible) {
      const format depth_format = format::d32_float;
      recipe.Set(pipeline_subobject_type::depth_stencil_format, &depth_format, 1);
      const uint32_t samples = vegfix::SoftEdges::kLayers, all = UINT32_MAX;
      recipe.Set(pipeline_subobject_type::sample_count, &samples, 1);
      recipe.Set(pipeline_subobject_type::sample_mask, &all, 1);
    }
    pipeline made = {0};
    if (!job.dev->create_pipeline(recipe.layout(), recipe.count(), recipe.data(), &made)) break;
    pipelines[visible ? 1 : 0] = made.handle;
  }
  if (pipelines.back() == 0) {
    ++g_layer_failures;
    g_part.Log(reshade::log::level::warning,
               "Failed to create the soft-edge pipelines for pixel shader " + HashName(job.ps_hash));
    DestroyLayers(job.dev, pipelines);
    pipelines = {};
  }
  return pipelines;
}

void ProcessJob(Job& job) {
  uint32_t rt_count = 0;
  {
    std::shared_lock lock(g_pipeline_mutex);
    auto it = g_pipelines.find(job.pipeline);
    if (it == g_pipelines.end() || it->second.serial != job.serial) return;
    rt_count = it->second.rt_count;
  }

  const Group group = Classify(*job.recipe);
  vegfix::PatchOptions options;
  uint64_t generation;
  {
    std::lock_guard lock(g_options_mutex);
    options = g_options[group];
    generation = g_options_generation[group];
  }
  ShaderCode replacement =
      GetPatchedShader(job.ps_hash, job.original_code, job.original_size, group, options, generation);
  if (replacement == nullptr) return;

  // With the game's own test the original pipeline stays bound; the source is kept for other settings.
  pipeline clone = {0};
  if (!options.original()) {
    shader_desc* ps = job.recipe->pixel_shader();
    ps->code = replacement->data();
    ps->code_size = replacement->size();
    if (!job.dev->create_pipeline(job.recipe->layout(), job.recipe->count(), job.recipe->data(), &clone)) {
      ++g_clone_failures;
      g_part.Log(reshade::log::level::warning,
                 "Failed to create patched pipeline for pixel shader " + HashName(job.ps_hash));
      return;
    }
  }

  pipeline previous = {0};
  {
    std::unique_lock lock(g_pipeline_mutex);
    auto it = g_pipelines.find(job.pipeline);
    if (it == g_pipelines.end() || it->second.serial != job.serial) {
      lock.unlock();
      if (clone.handle != 0)
        job.dev->destroy_pipeline(clone);  // the original went away while we were compiling; never bound
      return;
    }
    if (auto existing = g_clones.find(job.pipeline); existing != g_clones.end()) previous = existing->second;
    if (clone.handle != 0) g_clones[job.pipeline] = clone;
    else g_clones.erase(job.pipeline);
    g_clone_count = g_clones.size();
    Binds::Changed();
    const Source source = {job.dev, job.serial, job.ps_hash, group, job.recipe, job.original_code, job.original_size};
    if (g_sources.insert_or_assign(job.pipeline, source).second) ++g_source_count[group];
  }
  if (previous.handle != 0) RetirePipeline(job.dev, previous);

  // Characters in the G-buffer pass (several render targets) also get their layer pipelines, once.
  if (group == kCharacters && rt_count >= 4) {
    {
      std::shared_lock lock(g_pipeline_mutex);
      if (g_layer_pipelines.count(job.pipeline) != 0) rt_count = 0;
    }
    const LayerPipelines layers = rt_count != 0 ? CreateLayerPipelines(job) : LayerPipelines{};
    if (layers.back() != 0) {
      std::unique_lock lock(g_pipeline_mutex);
      auto it = g_pipelines.find(job.pipeline);
      if (it == g_pipelines.end() || it->second.serial != job.serial) {
        lock.unlock();
        DestroyLayers(job.dev, layers);
        return;
      }
      g_layer_pipelines[job.pipeline] = layers;
      g_layer_count = g_layer_pipelines.size();
      Binds::Changed();
    }
  }

  // A settings change while this job ran may have queued its rebuilds before this pipeline was a source.
  bool stale = false;
  {
    std::lock_guard lock(g_options_mutex);
    stale = generation != g_options_generation[group];
  }
  if (stale) EnqueueJob(job);
}

// Worker thread only: where a fog pipeline's shader finds the camera's jitter.
void FindFogView(const Job& job) {
  {
    std::shared_lock lock(g_pipeline_mutex);
    if (g_fog_pipelines.count(job.pipeline) == 0) return;
  }
  std::call_once(g_patcher_once, InitPatcher);
  if (!g_patcher->initialized()) return;
  FogView found;
  found.known = g_patcher->dxc().FindConstant(job.original_code, job.original_size, "View", "View_TemporalAAJitter",
                                              &found.view, &found.jitter);
  if (!found.known) {
    g_part.Log(reshade::log::level::warning,
               "Soft edges: the fog pass (" + HashName(job.ps_hash) + ") does not name the camera's jitter.");
    return;
  }
  std::unique_lock lock(g_pipeline_mutex);
  if (auto it = g_fog_pipelines.find(job.pipeline); it != g_fog_pipelines.end()) it->second = found;
  Binds::Changed();
}

// The worker's thread. It returns, never ends itself: the C runtime holds this DLL while a std::thread runs and lets
// go of it when the thread's function returns. Ending in FreeLibraryAndExitThread skipped that, and the DLL stayed
// loaded through ReShade's unload during the game's start (docs/one-addon.md, 3c's check 5).
void WorkerMain() {
  g_part.Log(reshade::log::level::info, "Worker thread started.");
  size_t processed = 0;
  size_t reported = 0;
  int64_t reported_ms = 0;
  for (;;) {
    // Once the queue has run dry, at most every 30 seconds.
    if (processed != reported && g_queue_size == 0 && NowMs() - reported_ms >= 30000) {
      reported = processed;
      reported_ms = NowMs();
      g_part.Log(reshade::log::level::info,
                 std::to_string(processed) +
                     " pipelines processed: " + std::to_string(g_source_count[kCharacters].load()) + " character and " +
                     std::to_string(g_source_count[kScenery].load()) + " scenery pipelines dithered, " +
                     std::to_string(g_clone_count.load()) + " patched pipelines live.");
    }
    Job job;
    {
      std::unique_lock lock(g_job_mutex);
      g_job_cv.wait_for(lock, std::chrono::milliseconds(250), [] { return g_worker_stop || !g_jobs.empty(); });
      if (g_worker_stop) break;
      const int64_t first_present = g_first_present_ms.load();
      if (g_jobs.empty() || first_present == 0 || NowMs() - first_present < kWorkerStartDelayMs) continue;
      job = std::move(g_jobs.front());
      g_jobs.pop_front();
      g_queue_size = g_jobs.size();
      g_job_device = job.dev;
    }
    FindFogView(job);
    ProcessJob(job);
    {
      std::lock_guard lock(g_job_mutex);
      g_job_device = nullptr;
    }
    g_job_cv.notify_all();  // ForgetDevice may be waiting for this job
    ++processed;
  }
  g_part.Log(reshade::log::level::info, "Worker thread stopped.");
}

void StartWorker() {
  std::lock_guard lock(g_job_mutex);
  if (g_worker != nullptr) return;
  g_worker_stop = false;
  g_worker = new std::thread(WorkerMain);
}

void StopWorker() {
  std::thread* worker = nullptr;
  {
    std::lock_guard lock(g_job_mutex);
    worker = g_worker;
    g_worker = nullptr;
    g_worker_stop = true;
    g_jobs.clear();
    g_queue_size = 0;
  }
  g_job_cv.notify_all();
  if (worker != nullptr) {
    worker->join();
    delete worker;
  }
}

// Switches a group to new patch options and rebuilds its dithered pipelines with them.
void ApplyOptions(Group group, const vegfix::PatchOptions& options) {
  {
    std::lock_guard lock(g_options_mutex);
    if (options == g_options[group]) return;
    g_options[group] = options;
    ++g_options_generation[group];
  }
  {
    std::lock_guard lock(g_patch_mutex);
    g_patched[group].clear();
  }
  std::vector<Job> jobs;
  {
    std::shared_lock lock(g_pipeline_mutex);
    for (const auto& [handle, source] : g_sources) {
      if (source.group != group) continue;
      jobs.push_back({source.dev, handle, source.serial, source.ps_hash, source.recipe, source.original_code,
                      source.original_size});
    }
  }
  for (auto& job : jobs) EnqueueJob(std::move(job));
  g_part.Log(reshade::log::level::info,
             "Rebuilding " + std::to_string(jobs.size()) + " " + kGroupNames[group] + " pipelines with new settings.");
}

// ---------------------------------------------------------------------------------------------
// ReShade events

// What the game has bound on a command list: the layers' draws and the soft-edge passes record native commands in
// the middle of the game's, and put this state back afterwards.
struct __declspec(uuid("3b8f1f2e-5d0c-4a7e-9c61-2f7e8d4b6a15")) CmdState {
  uint64_t original = 0;       // the pipeline the game bound
  uint64_t bound = 0;          // the pipeline actually bound: a patched clone or the original
  LayerPipelines layers = {};  // its layer pipelines, if any
  bool fog = false;            // it is the fog pass
  FogView fog_view;
  uint32_t rtv_count = 0;
  uint64_t rtvs[8] = {};
  uint64_t dsv = 0;
  float blend_factor[4] = {1.0f, 1.0f, 1.0f, 1.0f};  // D3D12's default; ReShade reports it with 8 bits per channel

  // Compute root signature and arguments, and the graphics descriptor tables.
  struct RootArg {
    enum Kind : uint8_t { kNone, kTable, kCbv, kSrv, kUav, kConstants } kind = kNone;
    uint64_t value = 0;               // GPU descriptor handle or GPU virtual address
    std::vector<uint32_t> constants;  // kConstants alone: with another kind they are of an argument before
    std::vector<uint8_t> constants_set;
  };
  uint64_t compute_layout = 0;
  std::vector<RootArg> compute;
  uint64_t graphics_layout = 0;
  std::vector<uint64_t> graphics_tables;
  std::vector<buffer_range> graphics_buffers;  // constant buffers bound as root descriptors

  // Set at the fog draw: the composite runs before the next command on this list.
  bool pending = false;
  uint64_t pending_scene = 0;
  uint32_t pending_state = 0;    // D3D12_RESOURCE_STATES
  float pending_jitter[2] = {};  // SoftEdges::Settings::jitter_back

  RootArg& ComputeArg(uint64_t layout, uint32_t index) {
    if (layout != compute_layout) {  // a new root signature: earlier arguments are gone
      compute_layout = layout;
      for (RootArg& arg : compute) arg.kind = RootArg::kNone;
    }
    if (compute.size() <= index) compute.resize(index + 1);
    return compute[index];
  }

  // A new graphics root signature: earlier arguments are gone.
  void GraphicsLayout(uint64_t layout) {
    if (layout == graphics_layout) return;
    graphics_layout = layout;
    graphics_tables.clear();
    graphics_buffers.clear();
  }

  // As a list begins. (What the vectors hold stays allocated: the game begins lists many times a frame.)
  void Reset() {
    std::vector<RootArg> args = std::move(compute);
    std::vector<uint64_t> tables = std::move(graphics_tables);
    std::vector<buffer_range> buffers = std::move(graphics_buffers);
    *this = CmdState();
    for (RootArg& arg : args) arg.kind = RootArg::kNone;
    tables.clear();
    buffers.clear();
    compute = std::move(args);
    graphics_tables = std::move(tables);
    graphics_buffers = std::move(buffers);
  }
};

CmdState* State(command_list* cmd_list) {
  return ff7r::OwnData<CmdState>::Of(cmd_list);
}

bool SoftEdgesOn() {
  return g_soft != nullptr && g_config.soft_edges && g_soft_active.load(std::memory_order_relaxed) &&
         g_active.load(std::memory_order_relaxed);
}

// Puts the game's state back after the add-on's compute passes. Binding no tables makes ReShade set the game's
// descriptor heaps again, and its compute root signature where it has set one; then the compute arguments,
// the graphics descriptor tables (the heaps were switched) and the pipeline.
void RestoreGameState(command_list* cmd_list, const CmdState& st) {
  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  cmd_list->bind_descriptor_tables(st.compute_layout != 0 ? shader_stage::all_compute : static_cast<shader_stage>(0),
                                   {st.compute_layout}, 0, 0, nullptr);
  for (uint32_t i = 0; i < st.compute.size(); ++i) {
    const auto& arg = st.compute[i];
    switch (arg.kind) {
      case CmdState::RootArg::kTable:
        native->SetComputeRootDescriptorTable(i, {arg.value});
        break;
      case CmdState::RootArg::kCbv:
        native->SetComputeRootConstantBufferView(i, arg.value);
        break;
      case CmdState::RootArg::kSrv:
        native->SetComputeRootShaderResourceView(i, arg.value);
        break;
      case CmdState::RootArg::kUav:
        native->SetComputeRootUnorderedAccessView(i, arg.value);
        break;
      case CmdState::RootArg::kConstants:
        for (uint32_t k = 0; k < arg.constants.size(); ++k)
          if (arg.constants_set[k]) native->SetComputeRoot32BitConstant(i, arg.constants[k], k);
        break;
      default:
        break;
    }
  }
  for (uint32_t i = 0; i < st.graphics_tables.size(); ++i)
    if (st.graphics_tables[i] != 0) native->SetGraphicsRootDescriptorTable(i, {st.graphics_tables[i]});
  if (st.bound != 0) native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(st.bound));
}

// After the fog draw: put the hair together in the lit scene. The scene colour is taken
// in the state it is in by then (OnBarrier follows it): in some frames the game takes it out of the render-target
// state right after the fog draw (to 0xC0, a shader resource), before any command the blend can run at. Leaving the
// blend out there was hair without its soft tips for that frame, single frames while the camera turns (2026-12-09).
void RunPendingComposite(command_list* cmd_list, CmdState* st) {
  if (st == nullptr || !st->pending) return;
  st->pending = false;
  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (!SoftEdgesOn()) return;
  vegfix::SoftEdges::Settings settings;
  for (uint32_t i = 0; i < settings.kTunes; ++i) settings.tune[i] = g_soft_tune[i].load();
  settings.depth = reinterpret_cast<ID3D12Resource*>(g_layers_depth.load());
  // (The motion only where the game has made it readable by compute shaders, as it does after the G-buffer pass.)
  if ((g_velocity_state.load() & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) != 0)
    settings.velocity = reinterpret_cast<ID3D12Resource*>(g_layers_velocity.load());
  ++(settings.velocity != nullptr ? g_kept : g_unkept);
  if (g_layers_velocity.load() == 0) ++g_no_velocity;
  else if (settings.velocity == nullptr) g_velocity_odd_state = g_velocity_state.load();
  std::copy_n(st->pending_jitter, 2, settings.jitter_back);
  settings.debug = g_soft_debug.load();
  const uint64_t asked = g_snapshot_asked.load();
  settings.present = g_presents.load();
  settings.snapshot = asked != 0 && settings.present <= asked + kRetirePresents;
  // (Ray Reconstruction alone asks for the colour before, and it runs where the light is ray-traced. NPC Motion.)
  settings.noise = settings.snapshot ? static_cast<uint32_t>(settings.present) | 0x80000000u : 0;
  // Out of the render-target state nothing see-through is drawn into it any more.
  settings.later = g_soft_later.load() && st->pending_state == D3D12_RESOURCE_STATE_RENDER_TARGET;
  if (st->pending_state != D3D12_RESOURCE_STATE_RENDER_TARGET) {
    g_blend_moved_state = st->pending_state;
    ++g_blends_moved;
  }
  g_soft->Composite(native, reinterpret_cast<ID3D12Resource*>(st->pending_scene),
                    static_cast<D3D12_RESOURCE_STATES>(st->pending_state), settings);
  g_unfinished = reinterpret_cast<uint64_t>(g_soft->unfinished());
  if (g_unfinished.load() != 0) ++g_waited;
  RestoreGameState(cmd_list, *st);
  ++g_composites;
}

// The game takes the scene colour out of the render-target state: all that is see-through is drawn, and nothing can
// have read the colour since the blend. Nearly always once a frame, for the depth of field or the upscaler. (Where low
// resolution smoke comes back over it afterwards, that lies before the hair whole.) The rest of the blend is recorded
// here, whatever the options say by now: until it is, half the hair is missing.
void FinishBlend(command_list* cmd_list, const CmdState& st, uint64_t scene, uint32_t state) {
  if (g_soft == nullptr || !g_unfinished.compare_exchange_strong(scene, 0)) return;
  if (!g_soft->Finish(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()),
                      reinterpret_cast<ID3D12Resource*>(scene), static_cast<D3D12_RESOURCE_STATES>(state)))
    return;
  RestoreGameState(cmd_list, st);
  ++g_finished;
}

uint64_t PackSize(uint32_t width, uint32_t height) {
  return static_cast<uint64_t>(width) << 32 | height;
}
uint64_t Pixels(uint64_t packed) {
  return (packed >> 32) * (packed & 0xFFFFFFFF);
}

// The size of a command list's first render target, or 0.
uint64_t TargetSize(command_list* cmd_list, const CmdState& st, resource* target) {
  if (st.rtv_count == 0 || st.rtvs[0] == 0) return 0;
  device* const dev = cmd_list->get_device();
  const resource res = dev->get_resource_from_view({st.rtvs[0]});
  if (res == 0) return 0;
  if (target != nullptr) *target = res;
  const resource_desc desc = dev->get_resource_desc(res);
  return PackSize(desc.texture.width, desc.texture.height);
}

// The motion's texture among a hair draw's targets: 16-bit pairs of the view's size.
void FindVelocity(command_list* cmd_list, const CmdState& st, uint64_t size) {
  constexpr uint32_t kTarget = 6;
  uint64_t found = 0;
  if (st.rtv_count > kTarget && st.rtvs[kTarget] != 0) {
    device* const dev = cmd_list->get_device();
    if (const resource res = dev->get_resource_from_view({st.rtvs[kTarget]}); res != 0) {
      const resource_desc desc = dev->get_resource_desc(res);
      const format format = desc.texture.format;
      if (PackSize(desc.texture.width, desc.texture.height) == size &&
          (format == format::r16g16_unorm || format == format::r16g16_typeless))
        found = res.handle;
    }
  }
  if (found != g_layers_velocity.load(std::memory_order_relaxed)) {
    g_layers_velocity = found;
    ++g_velocity_changes;
  }
}

// A character draw in the G-buffer pass: draw its layers first. `draw` repeats the game's draw call on the native
// command list.
template <typename Draw>
void DrawLayers(command_list* cmd_list, CmdState* st, Draw&& draw) {
  if (st == nullptr || st->layers.back() == 0 || st->dsv == 0 || !SoftEdgesOn()) return;
  const uint64_t size = TargetSize(cmd_list, *st, nullptr);
  if (size == 0) return;
  // The layers follow the largest G-buffer pass, the main view; smaller views (scene captures) get none.
  for (uint64_t largest = g_largest.load();
       Pixels(size) > Pixels(largest) && !g_largest.compare_exchange_weak(largest, size);) {
  }
  const uint32_t width = static_cast<uint32_t>(size >> 32), height = static_cast<uint32_t>(size);
  if (!g_soft->Matches(width, height)) {
    // Grow to a larger view at once. A smaller one is a scene capture, or the render resolution went down, which the
    // housekeeping at the presents follows.
    if (g_soft->width() != 0 && Pixels(size) <= Pixels(PackSize(g_soft->width(), g_soft->height()))) return;
    if (!g_soft->EnsureSize(width, height, g_presents.load())) return;
  }
  if (const uint64_t depth = cmd_list->get_device()->get_resource_from_view({st->dsv}).handle;
      depth != g_layers_depth.load(std::memory_order_relaxed))
    g_layers_depth = depth;
  FindVelocity(cmd_list, *st, size);

  auto* const native = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = {st->dsv};
  const float id = vegfix::SoftEdges::DrawId(g_layer_draws.fetch_add(1));
  const float blend_factor[4] = {id, id, id, id};
  g_layers_drawn = g_presents.load();
  native->OMSetBlendFactor(blend_factor);
  const auto draw_into = [&](uint64_t pipeline, D3D12_CPU_DESCRIPTOR_HANDLE targets,
                             D3D12_CPU_DESCRIPTOR_HANDLE depth) {
    native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(pipeline));
    native->OMSetRenderTargets(vegfix::SoftEdges::kTargets, &targets, TRUE, &depth);
    draw(native);
  };
  vegfix::SoftEdges::CentreSamples(native, true);
  draw_into(st->layers[0], g_soft->layer_rtvs(), g_soft->layer_dsv());
  vegfix::SoftEdges::CentreSamples(native, false);
  draw_into(st->layers[1], g_soft->visible_rtvs(), dsv);
  native->OMSetBlendFactor(st->blend_factor);
  D3D12_CPU_DESCRIPTOR_HANDLE rtvs[8];
  for (uint32_t i = 0; i < st->rtv_count; ++i) rtvs[i] = {st->rtvs[i]};
  native->OMSetRenderTargets(st->rtv_count, rtvs, FALSE, &dsv);
  native->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(st->bound));
}

// Counts the game's frame that has just ended: its hair draws and blends for the overlay, and the frames with hair
// drawn and none blended, which are hair without its soft tips for that frame: said once in 600 frames (the first 20
// times). The blends are recorded in the frames' order on the thread that begins them. The draws are recorded on
// others, ahead of it: near a frame's end they are partly the next one's.
void CountFrame() {
  static std::mutex mutex;
  static uint32_t draws_before = 0, blends_before = 0, window = 0, unblended = 0, lines = 0, unfinished = 0;
  std::lock_guard lock(mutex);
  const uint32_t draws = g_layer_draws.load(), blends = g_composites.load();
  g_layer_draws_shown = draws - draws_before;
  g_composites_shown = blends - blends_before;
  if (draws != draws_before && blends == blends_before) ++unblended;
  draws_before = draws;
  blends_before = blends;
  if (++window < 600) return;
  // (A blend may wait as this frame begins.)
  const uint32_t missed = g_waited.load() - g_finished.load(),
                 dropped = missed > unfinished + 1 ? missed - unfinished : 0;
  if ((unblended != 0 || dropped != 0) && lines < 20) {
    ++lines;
    g_part.Log(reshade::log::level::warning, "Soft edges: " + std::to_string(unblended) +
                                                 " of the last 600 frames had hair drawn and none " + "blended, " +
                                                 std::to_string(dropped) + " a blend that was not finished.");
  }
  unfinished = missed;
  window = 0;
  unblended = 0;
}

// The game clears the scene depth: a frame of its main view begins, before anything of it is drawn against that depth.
// The coverage is cleared here too, in the game's own command list: the blend leaves it clean, but a frame with no fog
// pass to blend after left its hair in it. (Until 2026-12-25 it was cleared at the present, on the queue ReShade
// names there. Frame generation presents from another queue, in the middle of the next frame.)
void BeginFrame(command_list* cmd_list) {
  if (!SoftEdgesOn()) {
    if (g_soft != nullptr) g_soft->Clear(nullptr);
    return;
  }
  g_soft->Clear(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()));
  CountFrame();
}

// The camera's jitter of the frame before less this frame's, in pixels, from the View buffer of the fog draw about to
// be recorded. False: it cannot be read (the kept light then keeps to the pixels, as before 2026-12-27).
bool ReadJitterBack(command_list* cmd_list, const CmdState& st, uint64_t size, float (&back)[2]) {
  const auto miss = [](JitterMiss why) {
    g_jitter_miss = why;
    return false;
  };
  if (!g_soft_jitter.load(std::memory_order_relaxed)) return miss(JitterMiss::kOff);
  if (!st.fog_view.known) return miss(JitterMiss::kShader);
  device* const dev = cmd_list->get_device();
  const ff7r::Layouts* const layouts = ff7r::Layouts::Of(dev);
  uint32_t param = 0;
  if (layouts == nullptr || !layouts->LocateRootConstantBuffer({st.graphics_layout}, shader_stage::pixel,
                                                               st.fog_view.view.reg, st.fog_view.view.space, &param))
    return miss(JitterMiss::kRegister);
  if (param >= st.graphics_buffers.size() || st.graphics_buffers[param].buffer == 0) return miss(JitterMiss::kUnbound);
  const buffer_range& range = st.graphics_buffers[param];
  float jitter[4];  // this frame's and the last's, in clip units (y up)
  void* mapped = nullptr;
  if (!dev->map_buffer_region(range.buffer, range.offset + st.fog_view.jitter, sizeof(jitter), map_access::read_only,
                              &mapped) ||
      mapped == nullptr)
    return miss(JitterMiss::kUnmapped);
  memcpy(jitter, mapped, sizeof(jitter));
  dev->unmap_buffer_region(range.buffer);
  const float x = (jitter[2] - jitter[0]) * 0.5f * static_cast<float>(size >> 32);
  const float y = (jitter[1] - jitter[3]) * 0.5f * static_cast<float>(static_cast<uint32_t>(size));
  if (!(std::abs(x) <= 1.01f && std::abs(y) <= 1.01f))
    return miss(JitterMiss::kRange);  // (each is within half a pixel)
  back[0] = x;
  back[1] = y;
  return true;
}

// The fog draw: the composite runs right after it, so the hair takes its light from fogged pixels.
void CheckFog(command_list* cmd_list, CmdState* st) {
  if (st == nullptr || !st->fog || !SoftEdgesOn()) return;
  resource scene = {0};
  const uint64_t size = TargetSize(cmd_list, *st, &scene);
  if (size == 0 || !g_soft->Matches(static_cast<uint32_t>(size >> 32), static_cast<uint32_t>(size))) return;
  // (The hair is recorded on other threads, near a frame's end partly for the next one.)
  if (g_presents.load() > g_layers_drawn.load() + 12) return;
  st->pending = true;
  st->pending_scene = scene.handle;
  st->pending_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  st->pending_jitter[0] = st->pending_jitter[1] = 0.0f;
  if (ReadJitterBack(cmd_list, *st, size, st->pending_jitter)) ++g_jitter_read;
}

void OnInitPipeline(device* device, pipeline_layout layout, uint32_t subobject_count,
                    const pipeline_subobject* subobjects, pipeline pipeline) {
  const shader_desc* ps = nullptr;
  PipelineInfo info;
  for (uint32_t i = 0; i < subobject_count; ++i) {
    const auto& sub = subobjects[i];
    switch (sub.type) {
      case pipeline_subobject_type::pixel_shader:
        ps = static_cast<const shader_desc*>(sub.data);
        break;
      case pipeline_subobject_type::render_target_formats:
        info.rt_count = std::min<uint32_t>(sub.count, 8);
        for (uint32_t k = 0; k < info.rt_count; ++k) info.rt_formats[k] = static_cast<const format*>(sub.data)[k];
        break;
      case pipeline_subobject_type::depth_stencil_format:
        info.ds_format = *static_cast<const format*>(sub.data);
        break;
      case pipeline_subobject_type::blend_state:
        info.blend0 = static_cast<const blend_desc*>(sub.data)->blend_enable[0];
        break;
      case pipeline_subobject_type::depth_stencil_state: {
        const auto* ds = static_cast<const depth_stencil_desc*>(sub.data);
        info.depth_test = ds->depth_enable;
        info.depth_write = ds->depth_write_mask;
        break;
      }
      default:
        break;
    }
  }
  if (ps == nullptr || ps->code == nullptr || ps->code_size == 0) return;

  info.ps_hash = ff7r::Crc32(ps->code, ps->code_size);
  info.dev = device;
  if (g_config.dump_shaders) DumpShader(info.ps_hash, *ps, info);
  // The fog pass draws into the scene colour (one float target) and reads the integrated fog volumes.
  const bool fog = info.rt_count == 1 && info.rt_formats[0] == format::r16g16b16a16_float &&
                   vegfix::ContainsName(ps->code, ps->code_size, kFogResourceName);
  {
    std::unique_lock lock(g_pipeline_mutex);
    info.serial = g_next_serial++;
    g_pipelines[pipeline.handle] = info;
    if (fog) {
      g_fog_pipelines[pipeline.handle] = {};
      g_fog_count = g_fog_pipelines.size();
      Binds::Changed();
    }
  }
  // (The fog pass's shader, which needs no patch, goes to the worker all the same: FindFogView.)
  if (!fog) {
    std::lock_guard lock(g_patch_mutex);
    if (g_unpatchable.count(info.ps_hash)) return;
  }

  // Pipelines that come out of an ID3D12PipelineLibrary cannot be modified in create_pipeline,
  // so every patched pipeline is a clone, built on the worker and bound in place of the original.
  auto recipe = std::make_shared<ff7r::PipelineRecipe>();
  if (!recipe->CopyFrom(layout, subobject_count, subobjects, g_blob_pool)) return;
  const shader_desc* copied_ps = recipe->pixel_shader();
  EnqueueJob({device, pipeline.handle, info.serial, info.ps_hash, recipe, copied_ps->code, copied_ps->code_size});
  StartWorker();
}

void OnDestroyPipeline(device* device, pipeline pipeline) {
  reshade::api::pipeline clone = {0};
  LayerPipelines layers = {};
  {
    std::unique_lock lock(g_pipeline_mutex);
    const size_t before = g_fog_pipelines.size() + g_clones.size() + g_layer_pipelines.size();
    g_pipelines.erase(pipeline.handle);
    if (g_fog_pipelines.erase(pipeline.handle) != 0) g_fog_count = g_fog_pipelines.size();
    if (auto it = g_sources.find(pipeline.handle); it != g_sources.end()) {
      --g_source_count[it->second.group];
      g_sources.erase(it);
    }
    if (auto it = g_clones.find(pipeline.handle); it != g_clones.end()) {
      clone = it->second;
      g_clones.erase(it);
      g_clone_count = g_clones.size();
    }
    if (auto it = g_layer_pipelines.find(pipeline.handle); it != g_layer_pipelines.end()) {
      layers = it->second;
      g_layer_pipelines.erase(it);
      g_layer_count = g_layer_pipelines.size();
    }
    if (g_fog_pipelines.size() + g_clones.size() + g_layer_pipelines.size() != before) Binds::Changed();
  }
  // The game only destroys a pipeline once the GPU is done with it, which covers the clone bound in its place and the
  // layers drawn with it.
  if (clone.handle != 0) device->destroy_pipeline(clone);
  DestroyLayers(device, layers);
}

void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline) {
  if (g_trace_state.load(std::memory_order_relaxed) == TraceState::kCapturing) {
    std::lock_guard lock(g_trace_mutex);
    g_trace_current[cmd_list] = pipeline.handle;
  }
  CmdState* const st = State(cmd_list);
  if (st != nullptr) {
    st->original = st->bound = pipeline.handle;
    st->layers = {};
    st->fog = false;
  }
  if ((stages & pipeline_stage::pixel_shader) == 0) return;
  if (g_clone_count.load(std::memory_order_relaxed) == 0 && g_layer_count.load(std::memory_order_relaxed) == 0 &&
      g_fog_count.load(std::memory_order_relaxed) == 0)
    return;

  const Bound known = Binds::Of(pipeline.handle, [&] {
    Bound found;
    std::shared_lock lock(g_pipeline_mutex);
    if (auto it = g_clones.find(pipeline.handle); it != g_clones.end()) found.clone = it->second.handle;
    if (auto it = g_layer_pipelines.find(pipeline.handle); it != g_layer_pipelines.end()) found.layers = it->second;
    if (auto it = g_fog_pipelines.find(pipeline.handle); it != g_fog_pipelines.end()) {
      found.fog = true;
      found.fog_view = it->second;
    }
    return found;
  });
  if (st != nullptr) {
    st->layers = known.layers;
    st->fog = known.fog;
    st->fog_view = known.fog_view;
  }
  if (known.clone != 0 && g_active.load(std::memory_order_relaxed)) {
    cmd_list->bind_pipeline(stages, reshade::api::pipeline{known.clone});
    if (st != nullptr) st->bound = known.clone;
  }
}

void OnInitCommandList(command_list* cmd_list) {
  ff7r::OwnData<CmdState>::Create(cmd_list);
}
void OnDestroyCommandList(command_list* cmd_list) {
  ff7r::OwnData<CmdState>::Destroy(cmd_list);
}

void OnResetCommandList(command_list* cmd_list) {
  if (CmdState* const st = State(cmd_list)) st->Reset();
}

void OnCloseCommandList(command_list* cmd_list) {
  RunPendingComposite(cmd_list, State(cmd_list));
}

void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (states[i] != dynamic_state::blend_constant) continue;
    for (int c = 0; c < 4; ++c) st->blend_factor[c] = static_cast<float>((values[i] >> (8 * c)) & 0xFF) / 255.0f;
  }
}

void OnBindRenderTargets(command_list* cmd_list, uint32_t count, const resource_view* rtvs, resource_view dsv) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  st->rtv_count = std::min<uint32_t>(count, 8);
  for (uint32_t i = 0; i < st->rtv_count; ++i) st->rtvs[i] = rtvs[i].handle;
  st->dsv = dsv.handle;
}

void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*) {
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  if ((stages & shader_stage::all_compute) != 0) {
    if (count == 0) st->ComputeArg(layout.handle, 0);  // SetComputeRootSignature
    for (uint32_t i = 0; i < count; ++i) {
      auto& arg = st->ComputeArg(layout.handle, first + i);
      arg.kind = CmdState::RootArg::kTable;
      arg.value = tables[i].handle;
    }
  }
  if ((stages & shader_stage::all_graphics) != 0) {
    st->GraphicsLayout(layout.handle);
    if (count != 0 && st->graphics_tables.size() < first + count) st->graphics_tables.resize(first + count);
    for (uint32_t i = 0; i < count; ++i) st->graphics_tables[first + i] = tables[i].handle;
  }
}

void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update) {
  if (update.count == 0 || update.descriptors == nullptr) return;
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  if ((stages & shader_stage::all_graphics) != 0 && update.type == descriptor_type::constant_buffer) {
    st->GraphicsLayout(layout.handle);
    if (st->graphics_buffers.size() <= param) st->graphics_buffers.resize(param + 1);
    st->graphics_buffers[param] = static_cast<const buffer_range*>(update.descriptors)[0];
  }
  if ((stages & shader_stage::all_compute) == 0) return;
  auto& arg = st->ComputeArg(layout.handle, param);
  arg.kind = CmdState::RootArg::kNone;
  // Root descriptors, as ReShade 6.8 reports them: constant buffers as a buffer range, shader resources and unordered
  // access views as the GPU virtual address.
  switch (update.type) {
    case descriptor_type::constant_buffer: {
      const buffer_range& range = static_cast<const buffer_range*>(update.descriptors)[0];
      if (auto* const buffer = reinterpret_cast<ID3D12Resource*>(range.buffer.handle)) {
        arg.kind = CmdState::RootArg::kCbv;
        arg.value = buffer->GetGPUVirtualAddress() + range.offset;
      }
      break;
    }
    case descriptor_type::buffer_shader_resource_view:
    case descriptor_type::acceleration_structure:
      arg.kind = CmdState::RootArg::kSrv;
      arg.value = *static_cast<const uint64_t*>(update.descriptors);
      break;
    case descriptor_type::buffer_unordered_access_view:
      arg.kind = CmdState::RootArg::kUav;
      arg.value = *static_cast<const uint64_t*>(update.descriptors);
      break;
    default:
      break;
  }
}

void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values) {
  if ((stages & shader_stage::all_compute) == 0 || count == 0) return;
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  auto& arg = st->ComputeArg(layout.handle, param);
  if (arg.kind != CmdState::RootArg::kConstants) {
    arg.constants.clear();
    arg.constants_set.clear();
  }
  arg.kind = CmdState::RootArg::kConstants;
  if (arg.constants.size() < first + count) {
    arg.constants.resize(first + count);
    arg.constants_set.resize(first + count);
  }
  std::memcpy(arg.constants.data() + first, values, count * sizeof(uint32_t));
  std::fill_n(arg.constants_set.begin() + first, count, uint8_t{1});
}

// Follows the scene colour's state between the fog draw and the composite (the event comes after the barrier).
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage* old_states,
               const resource_usage* new_states) {
  if (const uint64_t velocity = g_layers_velocity.load(std::memory_order_relaxed); velocity != 0) {
    for (uint32_t i = 0; i < count; ++i)
      if (const auto state = static_cast<uint32_t>(new_states[i]);
          resources[i].handle == velocity && (state & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0)
        g_velocity_state = state;
  }
  CmdState* const st = State(cmd_list);
  if (st == nullptr) return;
  const auto to_state = [&](uint32_t i) {
    const uint32_t state = static_cast<uint32_t>(new_states[i]);
    return (state & 0x80000000u) != 0 ? 0 : state;  // ReShade's "general" is D3D12's COMMON
  };
  if (st->pending) {
    for (uint32_t i = 0; i < count; ++i)
      if (resources[i].handle == st->pending_scene) st->pending_state = to_state(i);
    return;
  }
  const uint64_t scene = g_unfinished.load(std::memory_order_relaxed);
  if (scene == 0) return;
  for (uint32_t i = 0; i < count; ++i) {
    if (resources[i].handle != scene ||
        (static_cast<uint32_t>(old_states[i]) & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0)
      continue;
    if (const uint32_t state = to_state(i); (state & D3D12_RESOURCE_STATE_RENDER_TARGET) == 0) {
      FinishBlend(cmd_list, *st, scene, state);
      return;
    }
  }
}

bool OnDraw(command_list* cmd_list, uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex,
            uint32_t first_instance) {
  CountTraceDraw(cmd_list);
  CmdState* const st = State(cmd_list);
  RunPendingComposite(cmd_list, st);
  DrawLayers(cmd_list, st, [&](ID3D12GraphicsCommandList* native) {
    native->DrawInstanced(vertex_count, instance_count, first_vertex, first_instance);
  });
  CheckFog(cmd_list, st);
  return false;
}

bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance) {
  CountTraceDraw(cmd_list);
  CmdState* const st = State(cmd_list);
  RunPendingComposite(cmd_list, st);
  DrawLayers(cmd_list, st, [&](ID3D12GraphicsCommandList* native) {
    native->DrawIndexedInstanced(index_count, instance_count, first_index, vertex_offset, first_instance);
  });
  CheckFog(cmd_list, st);
  return false;
}

bool OnDrawIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t) {
  if (type != indirect_command::dispatch) CountTraceDraw(cmd_list);
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}

// Any other command after the fog draw runs the pending composite first.
bool OnDispatch(command_list* cmd_list, uint32_t, uint32_t, uint32_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyResource(command_list* cmd_list, resource, resource) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyBufferRegion(command_list* cmd_list, resource, uint64_t, resource, uint64_t, uint64_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyBufferToTexture(command_list* cmd_list, resource, uint64_t, uint32_t, uint32_t, resource, uint32_t,
                           const subresource_box*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyTextureRegion(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint32_t,
                         const subresource_box*, filter_mode) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnCopyTextureToBuffer(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint64_t,
                           uint32_t, uint32_t) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnResolveTextureRegion(command_list* cmd_list, resource, uint32_t, const subresource_box*, resource, uint32_t,
                            uint32_t, uint32_t, uint32_t, format) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearDepthStencil(command_list* cmd_list, resource_view dsv, const float* depth, const uint8_t*, uint32_t,
                         const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  // (The stencil alone is cleared once more after the base pass: `depth` is null there.)
  if (const uint64_t scene = g_layers_depth.load(std::memory_order_relaxed);
      depth != nullptr && scene != 0 && cmd_list->get_device()->get_resource_from_view(dsv).handle == scene)
    BeginFrame(cmd_list);
  return false;
}
bool OnClearRenderTarget(command_list* cmd_list, resource_view, const float[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearUavUint(command_list* cmd_list, resource_view, const uint32_t[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}
bool OnClearUavFloat(command_list* cmd_list, resource_view, const float[4], uint32_t, const rect*) {
  RunPendingComposite(cmd_list, State(cmd_list));
  return false;
}

void OnInitDevice(device* device) {
  ++g_device_count;
  // Both add-ons would patch the same shaders.
  for (const wchar_t* old : {L"FF7RebirthVegetationFix.addon64", L"FF7RebirthHairFix.addon64"}) {
    if (GetModuleHandleW(old) == nullptr || g_old_version_loaded != nullptr) continue;
    g_old_version_loaded = old;
    const std::string name = fs::path(old).stem().string();
    g_part.Log(reshade::log::level::warning, name +
                                                 ".addon64, this add-on's former name, is installed too. Delete it, " +
                                                 name + ".ini and the " + name + " folder.");
  }
  if (g_soft == nullptr && device->get_api() == device_api::d3d12) {
    auto* soft = new vegfix::SoftEdges();
    if (soft->Initialize(reinterpret_cast<ID3D12Device*>(device->get_native()), &g_soft_error)) {
      g_soft = soft;
    } else {
      g_part.Log(reshade::log::level::error, "Soft edges disabled: " + g_soft_error);
      delete soft;
    }
  }
  StartWorker();
}

// Forgets the pipelines of a device that goes away while others stay, and destroys its clones.
void ForgetDevice(device* device) {
  std::vector<reshade::api::pipeline> clones;
  {
    std::unique_lock lock(g_pipeline_mutex);
    std::erase_if(g_pipelines, [device](const auto& entry) { return entry.second.dev == device; });
    for (auto it = g_sources.begin(); it != g_sources.end();) {
      if (it->second.dev != device) {
        ++it;
        continue;
      }
      if (auto clone = g_clones.find(it->first); clone != g_clones.end()) {
        clones.push_back(clone->second);
        g_clones.erase(clone);
      }
      if (auto layers = g_layer_pipelines.find(it->first); layers != g_layer_pipelines.end()) {
        for (const uint64_t layer : layers->second) clones.push_back({layer});
        g_layer_pipelines.erase(layers);
      }
      --g_source_count[it->second.group];
      it = g_sources.erase(it);
    }
    g_clone_count = g_clones.size();
    g_layer_count = g_layer_pipelines.size();
    Binds::Changed();
  }
  // Its queued jobs would now fail their pipeline check anyway. Drop them, and wait for the job in progress, which
  // may be using the device.
  {
    std::unique_lock lock(g_job_mutex);
    std::erase_if(g_jobs, [device](const Job& job) { return job.dev == device; });
    g_queue_size = g_jobs.size();
    g_job_cv.wait(lock, [device] { return g_job_device != device; });
  }
  for (auto clone : clones) device->destroy_pipeline(clone);
  DestroyRetiredPipelines(true, device);
}

void OnDestroyDevice(device* device) {
  // Shader Injector, for one, opens and closes a device of its own while the game's is alive. With one GPU that is
  // the game's device again, but on a PC with two it can be a separate device, which must not take the game's
  // pipelines with it.
  if (--g_device_count > 0) {
    ForgetDevice(device);
    return;
  }
  StopWorker();
  std::vector<reshade::api::pipeline> clones;
  {
    std::unique_lock lock(g_pipeline_mutex);
    for (const auto& [original, clone] : g_clones) clones.push_back(clone);
    for (const auto& [original, layers] : g_layer_pipelines)
      for (const uint64_t layer : layers) clones.push_back({layer});
    g_clones.clear();
    g_layer_pipelines.clear();
    g_fog_pipelines.clear();
    g_fog_count = 0;
    g_sources.clear();
    g_pipelines.clear();
    for (auto& count : g_source_count) count = 0;
    g_clone_count = 0;
    g_layer_count = 0;
    Binds::Changed();
  }
  for (auto clone : clones) device->destroy_pipeline(clone);
  DestroyRetiredPipelines(true);
  delete g_soft;
  g_soft = nullptr;
}

// Why the latest blend without the camera's jitter had none, in brackets, or nothing. (Once told, forgotten.)
std::string JitterMissed() {
  const JitterMiss why = g_jitter_miss.exchange(JitterMiss::kNone);
  return why == JitterMiss::kNone ? "" : std::string(" (") + kJitterMisses[static_cast<uint32_t>(why)] + ")";
}

// At each present: says when the blending starts, or that it does not, follows the main view's size, and releases
// textures replaced by a resize.
void SoftEdgesHousekeeping() {
  static bool said_blend = false, said_moved = false, said_none = false, said_kept = false, said_later = false;
  static uint32_t draws_before = 0, presents_without_blend = 0;
  const uint32_t draws = g_layer_draws.load();
  const bool blends = g_composites.load() != 0, drawn = draws != draws_before;
  draws_before = draws;
  if (blends && !said_blend) {
    said_blend = true;
    g_part.Log(reshade::log::level::info, "Soft edges: blended after the fog pass (" + std::to_string(g_soft->width()) +
                                              "x" + std::to_string(g_soft->height()) + ").");
  }
  // Whether the light can be kept from frame to frame, once 300 blends have run.
  if (const uint32_t kept = g_kept.load(), unkept = g_unkept.load(); !said_kept && kept + unkept >= 300) {
    said_kept = true;
    char state[16];
    snprintf(state, sizeof(state), "0x%X", g_velocity_state.load());
    g_part.Log(reshade::log::level::info, "Soft edges: light kept along the hair's motion in " + std::to_string(kept) +
                                              " of " + std::to_string(kept + unkept) + " blends (motion in state " +
                                              state + "), with the camera's jitter in " +
                                              std::to_string(g_jitter_read.load()) + JitterMissed() + ".");
  }
  if (const uint32_t waited = g_waited.load(); !said_later && waited >= 300) {
    said_later = true;
    g_part.Log(reshade::log::level::info, "Soft edges: " + std::to_string(g_finished.load()) + " of " +
                                              std::to_string(waited) + " blends finished after what is see-through.");
  }
  // (Six presents a frame at the most: a hundred frames, or six hundred without frame generation.)
  if (!blends && drawn && ++presents_without_blend == 600 && !said_none) {
    said_none = true;
    g_part.Log(reshade::log::level::warning,
               "Soft edges: hair drawn at 600 presents without a fog pass to blend it after.");
  }
  // The first blend with the scene colour in another state than a render target's, with that state.
  if (!said_moved && g_blends_moved.load() != 0) {
    said_moved = true;
    char state[16];
    snprintf(state, sizeof(state), "0x%X", g_blend_moved_state.load());
    g_part.Log(reshade::log::level::info,
               std::string("Soft edges: blended with the scene colour in state ") + state +
                   " (the game had taken it out of the render-target state right after the fog draw).");
  }
  const uint64_t largest = g_largest.exchange(0), present = g_presents.load();
  if (g_soft == nullptr) return;
  // A smaller main view (a lower render resolution) at 120 presents that saw a G-buffer pass: shrink the coverage to
  // it. A present that saw none says nothing: a generated frame's.
  if (largest != 0) {
    const uint32_t width = static_cast<uint32_t>(largest >> 32), height = static_cast<uint32_t>(largest);
    if (g_soft->Matches(width, height)) {
      g_presents_smaller = 0;
    } else if (++g_presents_smaller > 120) {
      g_presents_smaller = 0;
      g_soft->EnsureSize(width, height, present);
    }
  }
  g_soft->ReleaseRetired(present, kRetirePresents);
}

void OnPresent(command_queue*, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  static bool toggle_down = false;
  static bool trace_down = false;
  static bool soft_down = false;
  static bool reload_down = false;
  SoftEdgesHousekeeping();
  ++g_presents;
  if (g_first_present_ms.load(std::memory_order_relaxed) == 0) g_first_present_ms = NowMs();
  if (KeyPressed(g_config.toggle_key, toggle_down)) g_active = !g_active;
  if (KeyPressed(g_config.soft_key, soft_down)) {
    if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) g_soft_debug = (g_soft_debug.load() + 1) % 4;
    else g_soft_active = !g_soft_active;
  }
  // For comparisons of settings in one session (tools/drive.py's ini= step).
  if (KeyPressed(g_config.reload_key, reload_down)) {
    if (g_soft != nullptr) {
      char line[384];
      snprintf(line, sizeof(line),
               "Soft edges since the last reload: %u blends with motion (%u used what was kept, %u knew the camera's "
               "jitter%s), %u without (%u had no "
               "motion target; its last other state 0x%X), %u changes of the motion target.",
               g_kept.exchange(0), g_soft->TakeHistoryUsed(), g_jitter_read.exchange(0), JitterMissed().c_str(),
               g_unkept.exchange(0), g_no_velocity.exchange(0), g_velocity_odd_state.exchange(0),
               g_velocity_changes.exchange(0));
      g_part.Log(reshade::log::level::info, line);
    }
    LoadOptions();
    g_soft_active = g_config.soft_edges;
    g_options_apply_at_ms = NowMs();
    if (const fs::path file = ReadIniString("SoftEdgesShader", L""); !file.empty() && g_soft != nullptr) {
      const ShaderCode code = ReadFile(file);
      g_soft_shader = code != nullptr && g_soft->ReplaceResolve(code->data(), code->size()) ? 1 : -1;
    }
  }
  if (KeyPressed(g_config.trace_key, trace_down) && g_trace_state == TraceState::kIdle)
    g_trace_state = TraceState::kArmed;

  const int64_t apply_at = g_options_apply_at_ms.load();
  if (apply_at != 0 && NowMs() >= apply_at) {
    g_options_apply_at_ms = 0;
    for (int group = 0; group < kGroupCount; ++group) ApplyOptions(static_cast<Group>(group), EffectiveOptions(group));
  }
  DestroyRetiredPipelines(false);

  switch (g_trace_state.load()) {
    case TraceState::kArmed:
      g_trace_state = TraceState::kCapturing;
      break;
    case TraceState::kCapturing:
      g_trace_state = TraceState::kIdle;
      WriteTrace();
      break;
    default:
      break;
  }
}

void OnOverlay(effect_runtime*) {
  if (g_old_version_loaded != nullptr)
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Delete %s (this add-on's former name) and restart.",
                       fs::path(g_old_version_loaded).string().c_str());
  bool active = g_active;
  if (ImGui::Checkbox("Enabled", &active)) {
    g_active = active;
    g_config.enabled = active;
    WriteIni("Enabled", active ? L"1" : L"0");
  }
  ImGui::SetItemTooltip("Switches between these settings and the game's original shaders instantly.");

  static constexpr const char* kHeadings[kGroupCount] = {"Characters: hair, fur, clothing",
                                                         "Scenery: trees, plants, grass and everything else"};
  bool changed = false;
  for (int group : {kScenery, kCharacters}) {
    auto& options = g_config.groups[group];
    ImGui::PushID(group);
    ImGui::SeparatorText(kHeadings[group]);
    const bool soft = group == kCharacters && g_config.soft_edges;
    if (group == kCharacters) {
      if (ImGui::Checkbox("Soft edges", &g_config.soft_edges)) {
        g_soft_active = g_config.soft_edges;
        WriteIni("SoftEdges", g_config.soft_edges ? L"1" : L"0");
        changed = true;
      }
      ImGui::SetItemTooltip(
          "Hair, fur, brows and lashes as fine as they are painted: every see-through layer blended, instead of the\n"
          "game's grain. Off: a clean cutout.");
    }
    if (!soft) {
      changed |= ImGui::SliderFloat("Opacity threshold", &options.threshold, 0.05f, 0.95f, "%.2f");
      if (ImGui::IsItemDeactivatedAfterEdit()) WriteIniFloat(kThresholdKeys[group], options.threshold);
      ImGui::SetItemTooltip(
          "Pixels more opaque than this are drawn.\nLower = fuller hair and leaves, higher = thinner. Default %.2f.",
          kDefaults[group].threshold);
      changed |= ImGui::SliderFloat("Dither strength", &options.dither_strength, 0.0f, 1.0f, "%.2f");
      if (ImGui::IsItemDeactivatedAfterEdit()) WriteIniFloat(kDitherKeys[group], options.dither_strength);
      ImGui::SetItemTooltip("0 = no dithering (clean alpha test). 1 = the game's original dithering. Default %.2f.",
                            kDefaults[group].dither_strength);
      ImGui::BeginDisabled(options.original());
      if (ImGui::Button("Game's dithering")) {
        options = {0.5f, 1.0f};
        WriteIniFloat(kThresholdKeys[group], options.threshold);
        WriteIniFloat(kDitherKeys[group], options.dither_strength);
        changed = true;
      }
      ImGui::EndDisabled();
      ImGui::SetItemTooltip(
          "Threshold 0.50 with dither strength 1.00 is the game's own test; these shaders are then left alone.");
      ImGui::SameLine();
    }
    ImGui::TextDisabled("%zu dithered pipelines", g_source_count[group].load());
    if (soft) {
      if (g_soft == nullptr)
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Soft edges unavailable: %s",
                           g_soft_error.empty() ? "no D3D12 device" : g_soft_error.c_str());
      else
        ImGui::TextDisabled("%zu soft-edge pipelines; last frame %u hair draws, %u blends%s", g_layer_count.load(),
                            g_layer_draws_shown.load(), g_composites_shown.load(),
                            g_soft_active ? "" : " (off: hotkey)");
    }
    ImGui::PopID();
  }
  ImGui::Spacing();
  if (ImGui::Button("Reset to defaults")) {
    for (int group = 0; group < kGroupCount; ++group) {
      g_config.groups[group] = kDefaults[group];
      WriteIniFloat(kThresholdKeys[group], kDefaults[group].threshold);
      WriteIniFloat(kDitherKeys[group], kDefaults[group].dither_strength);
    }
    g_soft_active = true;
    WriteIni("SoftEdges", L"1");
    g_config.soft_edges = true;
    changed = true;
  }
  if (changed) {
    for (auto& options : g_config.groups) {
      options.threshold = Round2(options.threshold);
      options.dither_strength = Round2(options.dither_strength);
    }
    g_options_apply_at_ms = NowMs() + 300;
  }

  ImGui::Spacing();
  if (g_patcher_failed) ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Patching disabled: %s", g_patcher_error.c_str());
  size_t dithered = 0;
  {
    std::lock_guard lock(g_patch_mutex);
    dithered = g_dithered.size();
  }
  ImGui::Text("Dithered shaders found: %zu   patched pipelines live: %zu", dithered, g_clone_count.load());
  if (g_queue_size != 0) ImGui::Text("Working... %zu pipelines queued", g_queue_size.load());
  if (g_patch_failures != 0 || g_clone_failures != 0 || g_layer_failures != 0)
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Failures: %zu patch, %zu pipeline, %zu soft edge (see ReShade.log)",
                       g_patch_failures.load(), g_clone_failures.load(), g_layer_failures.load());

  if (ImGui::CollapsingHeader("Developer")) {
    ImGui::Text("Shaders analysed this session: %zu", g_shaders_checked.load());
    bool dump = g_config.dump_shaders;
    if (ImGui::Checkbox("Dump pixel shaders (applies to new pipelines)", &dump)) {
      g_config.dump_shaders = dump;
      WriteIni("DumpShaders", dump ? L"1" : L"0");
    }
    ImGui::Text("Shaders dumped this session: %zu", g_dump_count.load());
    if (ImGui::Button("Trace next frame") && g_trace_state == TraceState::kIdle) g_trace_state = TraceState::kArmed;
    if (!g_last_trace_file.empty()) ImGui::Text("Last trace: %s", g_last_trace_file.c_str());
    int debug = static_cast<int>(g_soft_debug.load());
    ImGui::TextUnformatted("Soft edges view:");
    ImGui::SameLine();
    bool view_changed = ImGui::RadioButton("Normal", &debug, 0);
    ImGui::SameLine();
    view_changed |= ImGui::RadioButton("Opacity", &debug, 1);
    ImGui::SameLine();
    view_changed |= ImGui::RadioButton("Light", &debug, 2);
    ImGui::SameLine();
    view_changed |= ImGui::RadioButton("The game's hair", &debug, 3);
    if (view_changed) g_soft_debug = static_cast<uint32_t>(debug);
  }
}

void Initialize() {
  const fs::path& dir = g_part.folder;
  g_data_dir = g_part.files;
  // What our parts ask of the game's shaders, kept from one game start to the next (common/dxc.hpp).
  if (const std::string kept = ff7r::KeepAnswers(g_part.files); !kept.empty())
    g_part.Log(reshade::log::level::info, kept);
  ImportOldSettings(dir);
  LoadConfig();
  LoadOverrides();
  OpenCache();
  char summary[256];
  snprintf(
      summary, sizeof(summary),
      "Scenery: threshold %.2f, dither strength %.2f. Characters: threshold %.2f, dither strength %.2f, soft edges %s. "
      "%zu cached non-dithered shaders, %zu loose overrides.",
      g_options[kScenery].threshold, g_options[kScenery].dither_strength, g_options[kCharacters].threshold,
      g_options[kCharacters].dither_strength, g_config.soft_edges ? "on" : "off", g_unpatchable.size(),
      g_overrides.size());
  g_part.Log(reshade::log::level::info, summary);
}

}  // namespace

// For NPC Motion's Ray Reconstruction (FF7RebirthMods, NpcMotion/src/ray_reconstruction.cpp): the scene colour as it
// was right before this frame's hair was put together in it, which DLSS-RR takes as its colour before transparency
// (NVIDIA's DLSS-RR Integration Guide, 3.4.11): what the layers add is then a transparency over a surface whose
// history it keeps, where moving soft hair over the scene behind left that surface's noise without history
// (FF7RebirthRayTracing, 2026-12-06: the sparkles in a man's curly hair). `format` is the DXGI format wanted (Ray
// Reconstruction's colour's; 0: the scene colour's). 1 with the snapshot (the scene colour's size, in
// NON_PIXEL_SHADER_RESOURCE, in the current evaluation's format) and its source texture, when a blend was recorded
// since the last call, else 0: the blend and the evaluation of a frame are recorded one after the other, and a frame
// without a blend has no snapshot. The call asks for the snapshots: kRetirePresents presents without one, the composite
// takes none.
extern "C" __declspec(dllexport) int FF7VH_ColorBeforeSoftEdges(int format, void** texture, void** scene) {
  if (texture == nullptr || scene == nullptr) return 0;
  *texture = nullptr;
  *scene = nullptr;
  const uint64_t present = g_presents.load();
  g_snapshot_asked = present != 0 ? present : 1;
  if (g_soft == nullptr || !SoftEdgesOn()) return 0;
  ID3D12Resource* copied = nullptr;
  ID3D12Resource* const snapshot = g_soft->snapshot(static_cast<DXGI_FORMAT>(format), &copied);
  g_soft->DropSnapshot();
  if (snapshot == nullptr) return 0;
  *texture = snapshot;
  *scene = copied;
  return 1;
}
static_assert(std::is_same_v<decltype(&FF7VH_ColorBeforeSoftEdges), ff7r::links::ColorBeforeSoftEdgesFn>);

namespace {

void Load(HMODULE) {
  Initialize();
  ff7r::Layouts::RegisterEvents();
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawIndirect);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(OnBindRenderTargets);
  reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
  reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::register_event<reshade::addon_event::copy_resource>(OnCopyResource);
  reshade::register_event<reshade::addon_event::copy_buffer_region>(OnCopyBufferRegion);
  reshade::register_event<reshade::addon_event::copy_buffer_to_texture>(OnCopyBufferToTexture);
  reshade::register_event<reshade::addon_event::copy_texture_region>(OnCopyTextureRegion);
  reshade::register_event<reshade::addon_event::copy_texture_to_buffer>(OnCopyTextureToBuffer);
  reshade::register_event<reshade::addon_event::resolve_texture_region>(OnResolveTextureRegion);
  reshade::register_event<reshade::addon_event::clear_depth_stencil_view>(OnClearDepthStencil);
  reshade::register_event<reshade::addon_event::clear_render_target_view>(OnClearRenderTarget);
  reshade::register_event<reshade::addon_event::clear_unordered_access_view_uint>(OnClearUavUint);
  reshade::register_event<reshade::addon_event::clear_unordered_access_view_float>(OnClearUavFloat);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  ff7r::Layouts::UnregisterEvents();
}

// In the combined add-on, NPC Motion's call for the colour before the soft edges comes here directly.
void Link() {
  ff7r::links::ColorBeforeSoftEdges().fn = &FF7VH_ColorBeforeSoftEdges;
}

}  // namespace

constinit const ff7r::PartEntry ff7r::parts::kVegetationAndHairFix{.part = &g_part,
                                                                   .title = "Vegetation and Hair Fix",
                                                                   .load = Load,
                                                                   .unload = Unload,
                                                                   .overlay = OnOverlay,
                                                                   .link = Link};
