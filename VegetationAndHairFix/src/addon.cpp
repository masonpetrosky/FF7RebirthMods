// FF7 Rebirth Vegetation and Hair Fix
// ReShade add-on that removes the dithered (screen-door) opacity on foliage, hair and other masked
// materials by patching the game's pixel shaders as their pipelines are created. Characters and
// scenery have separate settings; characters get soft edges, the thin parts of hair and fur blended
// over the scene (soft_edges.*). Called FF7 Rebirth Hair Fix before 0.2.0 and FF7 Rebirth Vegetation Fix before
// 0.3.0.
// SPDX-License-Identifier: MIT
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <mutex>

#include "common/links.hpp"
#include "runtime.hpp"

namespace vegfix::runtime {
std::atomic<bool> g_active{true};
static std::atomic<float> scenery_cutoff{0};
extern "C" __declspec(dllexport) float FF7VH_SceneryCutoff() {
  return g_active.load() ? scenery_cutoff.load() : 0.0f;
}
static_assert(std::is_same_v<decltype(&FF7VH_SceneryCutoff), ff7r::links::SceneryCutoffFn>);
std::atomic<uint64_t> g_presents{0};
std::atomic<bool> g_soft_active{true};  // the setting, flipped by the hotkey
std::atomic<bool> g_soft_later{true};
std::atomic<bool> g_soft_jitter{true};  // SoftEdgesJitter=0 (development): the kept light ignores the jitter
std::atomic<uint32_t> g_soft_debug{0};
std::atomic<float> g_soft_tune[vegfix::SoftEdges::Settings::kTunes] = {1.0f, 0.001f, 32.0f, 0.78f,
                                                                       24.0f};  // SoftEdges::Settings::tune

std::atomic<bool> g_soft_enabled{true};
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

using ff7r::KeyPressed;
ff7r::Part g_part("VegetationAndHairFix");  // its log lines and settings

std::wstring Widen(const char* s) {
  return std::wstring(s, s + strlen(s));
}

std::wstring ReadIniString(const char* key, const wchar_t* fallback) {
  return g_part.ReadIniString(Widen(key).c_str(), fallback);
}
namespace {
std::mutex devices;
size_t device_count = 0;
constexpr const char* kThresholdKeys[kGroupCount] = {"Threshold", "SceneryThreshold"};
constexpr const char* kDitherKeys[kGroupCount] = {"DitherStrength", "SceneryDitherStrength"};
// Threshold 0.40 for both by default (the user's pick from play, 2026-11-07): with soft edges, character parts more
// opaque than that are drawn solid; scenery gets a clean alpha test. With soft edges off, characters keep dithering.
constexpr vegfix::PatchOptions kDefaults[kGroupCount] = {{0.4f, 1.0f}, {0.4f, 0.0f}};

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

Config g_config;                                // edited by the overlay (render thread only)
const wchar_t* g_old_version_loaded = nullptr;  // the add-on file of a former name that is installed too
std::atomic<int64_t> g_options_apply_at_ms{0};  // debounced slider changes
// ---------------------------------------------------------------------------------------------
// Configuration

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
  std::error_code ec;
  const bool from_vegetation = fs::exists(vegetation_ini, ec);
  if (ec || (!from_vegetation && !fs::exists(hair_ini, ec))) return;
  const fs::path& old_ini = from_vegetation ? vegetation_ini : hair_ini;
  const wchar_t* old_section = from_vegetation ? L"VegetationFix" : L"HairFix";
  wchar_t section[32768];
  const auto length = GetPrivateProfileSectionW(old_section, section, 32768, old_ini.c_str());
  if (!length || length >= 32766) return;
  const auto read_old = [&](const char* key) {
    const auto prefix = Widen(key) + L"=";
    for (auto* line = section; *line; line += wcslen(line) + 1)
      if (!_wcsnicmp(line, prefix.c_str(), prefix.size())) return std::wstring(line + prefix.size());
    return std::wstring{};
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
  for (const auto& [key, old_key] : keys) {
    const auto value = read_old(old_key);
    if (value.empty() || HasIniKey(key)) continue;
    if (!g_part.WriteMigrationKey(Widen(key).c_str(), value.c_str())) return;
  }
  if (!g_part.WriteMigrationKey(L"ImportedOldSettings", L"1")) return;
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

void ShareCutoff() {
  const auto options = EffectiveOptions(kScenery);
  scenery_cutoff = options.dither_strength == 0.0f ? options.threshold : 0.0f;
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
  g_soft_enabled = g_config.soft_edges;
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
  g_soft_active = g_config.soft_edges;
  g_config.dump_shaders = ReadIniInt("DumpShaders", 0) != 0;
  SetDumpShaders(g_config.dump_shaders);
  g_config.toggle_key = ReadIniInt("ToggleKey", 0);
  g_config.trace_key = ReadIniInt("TraceKey", 0);
  g_active = g_config.enabled;
}
void OnInitDevice(device* device) {
  std::lock_guard lock(devices);
  ++device_count;
  // Both add-ons would patch the same shaders.
  for (const wchar_t* old : {L"FF7RebirthVegetationFix.addon64", L"FF7RebirthHairFix.addon64"}) {
    if (GetModuleHandleW(old) == nullptr || g_old_version_loaded != nullptr) continue;
    g_old_version_loaded = old;
    const std::string name = fs::path(old).stem().string();
    g_part.Log(reshade::log::level::warning, name +
                                                 ".addon64, this add-on's former name, is installed too. Delete it, " +
                                                 name + ".ini and the " + name + " folder.");
  }

  InitComposition(device);
  StartPatching();
}

void OnDestroyDevice(device* device) {
  std::lock_guard lock(devices);
  if (!device_count) return;
  StopPatching(device, --device_count == 0);
  StopComposition(device);
}

void OnPresent(command_queue* queue, swapchain*, const rect*, const rect*, uint32_t, const rect*) {
  static bool toggle_down = false;
  static bool trace_down = false;
  static bool soft_down = false;
  static bool reload_down = false;
  SoftEdgesHousekeeping(queue->get_device());
  ++g_presents;
  if (KeyPressed(g_config.toggle_key, toggle_down)) g_active = !g_active;
  if (KeyPressed(g_config.soft_key, soft_down)) {
    if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) g_soft_debug = (g_soft_debug.load() + 1) % 4;
    else g_soft_active = !g_soft_active;
  }
  // For comparisons of settings in one session (tools/drive.py's ini= step).
  if (KeyPressed(g_config.reload_key, reload_down)) {
    ReportHistory();
    LoadOptions();
    g_soft_active = g_config.soft_edges;
    g_options_apply_at_ms = NowMs();

    ReloadResolve();
  }

  const int64_t apply_at = g_options_apply_at_ms.load();
  if (apply_at != 0 && NowMs() >= apply_at) {
    g_options_apply_at_ms = 0;
    for (int group = 0; group < kGroupCount; ++group) ApplyOptions(static_cast<Group>(group), EffectiveOptions(group));
    ShareCutoff();
  }

  PresentPatches(KeyPressed(g_config.trace_key, trace_down));
}

void OnOverlay(effect_runtime*) {
  const auto patches = ReadPatchStatus();
  const auto shaders = ReadShaderStatus();
  const auto composition = ReadSoftStatus();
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
    ImGui::TextDisabled("%zu dithered pipelines", patches.sources[group]);
    if (soft) {
      if (!composition.available)
        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Soft edges unavailable: %s",
                           composition.error.empty() ? "no D3D12 device" : composition.error.c_str());
      else
        ImGui::TextDisabled("%zu soft-edge pipelines; last frame %u hair draws, %u blends%s", patches.layers,
                            composition.draws, composition.blends, g_soft_active ? "" : " (off: hotkey)");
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
    g_soft_enabled = g_config.soft_edges;
    for (auto& options : g_config.groups) {
      options.threshold = Round2(options.threshold);
      options.dither_strength = Round2(options.dither_strength);
    }
    g_options_apply_at_ms = NowMs() + 300;
  }

  ImGui::Spacing();
  if (!shaders.error.empty())
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Patching disabled: %s", shaders.error.c_str());

  const size_t dithered = shaders.dithered;
  ImGui::Text("Dithered shaders found: %zu   patched pipelines live: %zu", dithered, patches.clones);
  if (patches.queued != 0) ImGui::Text("Working... %zu pipelines queued", patches.queued);
  if (shaders.failures != 0 || patches.clone_failures != 0 || (patches.layer_failures + shaders.layer_failures) != 0)
    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "Failures: %zu patch, %zu pipeline, %zu soft edge (see ReShade.log)",
                       shaders.failures, patches.clone_failures, (patches.layer_failures + shaders.layer_failures));

  if (ImGui::CollapsingHeader("Developer")) {
    ImGui::Text("Shaders analysed this session: %zu", shaders.checked);
    bool dump = g_config.dump_shaders;
    if (ImGui::Checkbox("Dump pixel shaders (applies to new pipelines)", &dump)) {
      g_config.dump_shaders = dump;
      SetDumpShaders(dump);
      WriteIni("DumpShaders", dump ? L"1" : L"0");
    }
    ImGui::Text("Shaders dumped this session: %zu", patches.dumped);
    if (ImGui::Button("Trace next frame")) RequestTrace();
    if (!patches.last_trace.empty()) ImGui::Text("Last trace: %s", patches.last_trace.c_str());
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
  // What our parts ask of the game's shaders, kept from one game start to the next (common/dxc.hpp).
  if (const std::string kept = ff7r::KeepAnswers(g_part.files); !kept.empty())
    g_part.Log(reshade::log::level::info, kept);
  ImportOldSettings(dir);
  LoadConfig();

  const PatchOptions options[kGroupCount] = {EffectiveOptions(kCharacters), EffectiveOptions(kScenery)};
  InitializeShaders(options, g_config.soft_edges);
  ShareCutoff();
}

void Load(HMODULE) {
  Initialize();
  ff7r::Layouts::RegisterEvents();
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);

  RegisterPipelines(g_config.dump_shaders);
  RegisterComposition();
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  ff7r::Layouts::UnregisterEvents();
}

// In the combined add-on, NPC Motion's call for the colour before the soft edges comes here directly.
void Link() {
  ff7r::links::SceneryCutoff().fn = &FF7VH_SceneryCutoff;
  ff7r::links::AcquireColorBeforeSoftEdges().fn = &FF7VH_AcquireColorBeforeSoftEdges;
  ff7r::links::ColorBeforeSoftEdges().fn = &FF7VH_ColorBeforeSoftEdges;
}

}  // namespace

}  // namespace vegfix::runtime

using namespace vegfix::runtime;
constinit const ff7r::PartEntry ff7r::parts::kVegetationAndHairFix{.part = &g_part,
                                                                   .title = "Vegetation and Hair Fix",
                                                                   .load = Load,
                                                                   .unload = Unload,
                                                                   .overlay = OnOverlay,
                                                                   .link = Link};
