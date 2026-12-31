// SPDX-License-Identifier: MIT
#include "shader_cache.hpp"

#include <fstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "runtime.hpp"

namespace vegfix::runtime {
namespace {
// Bump whenever the patcher's output changes so stale cache entries are ignored.
constexpr int kPatcherVersion = 2;

// Patch options in effect, per group. Changing a group's options re-patches its dithered pipelines
// on the worker.
vegfix::PatchOptions g_options[kGroupCount];
uint64_t g_options_generation[kGroupCount] = {};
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

std::unordered_map<uint32_t, ShaderCode> g_layer_shaders;  // the worker's alone, as is the next
std::unordered_set<uint32_t> g_layer_unusable;             // shaders that have no layers' variant
std::atomic<size_t> g_layer_failures{0};
}  // namespace

std::string HashName(uint32_t hash) {
  char buf[16];
  snprintf(buf, sizeof(buf), "0x%08X", hash);
  return buf;
}

// ---------------------------------------------------------------------------------------------
// Patched shader lookup

ShaderCode ReadFile(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return nullptr;
  auto code =
      std::make_shared<std::vector<uint8_t>>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (code->size() < 32 || memcmp(code->data(), "DXBC", 4) != 0) return nullptr;
  const auto word = [&](size_t offset) {
    uint32_t n;
    memcpy(&n, code->data() + offset, 4);
    return n;
  };
  const auto parts = word(28);
  if (word(24) != code->size() || !parts || parts > (code->size() - 32) / 4) return nullptr;
  bool program = false;
  for (size_t i = 0; i < parts; ++i) {
    const size_t at = word(32 + i * 4);
    if (at < 32 + 4ull * parts || at > code->size() - 8 || word(at + 4) > code->size() - at - 8) return nullptr;
    if (!memcmp(code->data() + at, "DXIL", 4) && word(at + 4) >= 24) program = true;
  }
  if (!program) return nullptr;
  return code;
}

void StoreShader(const fs::path& path, const ShaderCode& code) {
  auto temp = path;
  temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
  std::ofstream out(temp, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(code->data()), static_cast<std::streamsize>(code->size()));
  out.close();
  if (!out || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(temp.c_str());
}

void LoadOverrides() {
  std::error_code ec;
  const fs::path dir = g_part.files / "shaders";
  if (!fs::is_directory(dir, ec)) return;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    uint32_t hash = 0;
    if (entry.path().extension() != ".cso" || sscanf_s(entry.path().stem().string().c_str(), "0x%8X", &hash) != 1)
      continue;
    if (auto code = ReadFile(entry.path())) g_overrides[hash] = std::move(code);
  }
}

// cache\v<N>\not_dithered.txt  confirmed non-dithered shaders only
// cache\v<N>\t<T>_s<S>\0x*.cso  patched shaders, per option set
fs::path CacheRoot() {
  return g_part.files / "cache" / ("v" + std::to_string(kPatcherVersion));
}

fs::path OptionsCacheDir(const vegfix::PatchOptions& options) {
  char key[48];
  snprintf(key, sizeof(key), "t%.2f_s%.2f", options.threshold, options.dither_strength);
  return CacheRoot() / key;
}

void OpenCache() {
  std::error_code ec;
  fs::create_directories(CacheRoot(), ec);
  // The old index.txt also contains transient patch failures. Reuse the compiled
  // shaders but classify the negative entries again once.
  const fs::path index_path = CacheRoot() / "not_dithered.txt";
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
    if (generation == g_options_generation[group]) {
      if (auto it = g_patched[group].find(hash); it != g_patched[group].end()) return it->second;
    }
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
        // Suppress repeated failures in this session only. A later launch may succeed.
        {
          std::lock_guard lock(g_patch_mutex);
          g_unpatchable.insert(hash);
        }
        return nullptr;
    }
  }

  if (patched != nullptr && !from_cache) {
    std::error_code ec;
    fs::create_directories(cache_dir, ec);
    StoreShader(cache_file, patched);
  }

  std::lock_guard lock(g_patch_mutex);
  if (patched == nullptr) {
    if (g_unpatchable.insert(hash).second) g_cache_index << HashName(hash) << "\n" << std::flush;
    return nullptr;
  }
  g_dithered.insert(hash);
  if (generation == g_options_generation[group]) g_patched[group].emplace(hash, patched);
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
    StoreShader(cache_file, shader);
  }
  g_layer_shaders.emplace(hash, shader);
  return shader;
}

void InitializeShaders(const PatchOptions (&options)[kGroupCount], bool soft) {
  for (int group = 0; group < kGroupCount; ++group) g_options[group] = options[group];
  LoadOverrides();
  OpenCache();
  char summary[256];
  snprintf(
      summary, sizeof(summary),
      "Scenery: threshold %.2f, dither strength %.2f. Characters: threshold %.2f, dither strength %.2f, soft edges %s. "
      "%zu cached non-dithered shaders, %zu loose overrides.",
      g_options[kScenery].threshold, g_options[kScenery].dither_strength, g_options[kCharacters].threshold,
      g_options[kCharacters].dither_strength, soft ? "on" : "off", g_unpatchable.size(), g_overrides.size());
  g_part.Log(reshade::log::level::info, summary);
}

ShaderStatus ReadShaderStatus() {
  std::lock_guard lock(g_patch_mutex);
  return {g_dithered.size(), g_patch_failures.load(), g_shaders_checked.load(), g_layer_failures.load(),
          g_patcher_failed ? g_patcher_error : ""};
}

bool KnownUnpatchable(uint32_t hash) {
  std::lock_guard lock(g_patch_mutex);
  return g_unpatchable.count(hash) != 0;
}

bool ChangeOptions(Group group, const PatchOptions& options) {
  std::lock_guard lock(g_patch_mutex);
  if (options == g_options[group]) return false;
  g_options[group] = options;
  ++g_options_generation[group];
  g_patched[group].clear();
  return true;
}

PatchRequest CurrentOptions(Group group) {
  std::lock_guard lock(g_patch_mutex);
  return {g_options[group], g_options_generation[group]};
}

FogView InspectFog(const void* code, size_t size) {
  std::call_once(g_patcher_once, InitPatcher);
  FogView found;
  if (g_patcher->initialized())
    found.known =
        g_patcher->dxc().FindConstant(code, size, "View", "View_TemporalAAJitter", &found.view, &found.jitter);
  return found;
}

}  // namespace vegfix::runtime
