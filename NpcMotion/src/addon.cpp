// NPC Motion settings, overlay, cross-add-on links and lifecycle.
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <chrono>
#include <filesystem>
#include <reshade.hpp>

#include "common/addon.hpp"
#include "common/key_name.hpp"
#include "common/layouts.hpp"
#include "common/links.hpp"
#include "descriptor_mirror.hpp"
#include "dlss_fg.hpp"
#include "dlss_models.hpp"
#include "dlss_probe.hpp"
#include "motion_runtime.hpp"
#include "ray_reconstruction.hpp"
#include "rr_preset.hpp"

using namespace reshade::api;

#ifdef FF7_MARKER_TRIAL
#include "marker_trial.hpp"
#endif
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

namespace npcmotion::runtime {
ff7r::Part g_part("NpcMotion");  // its log lines and settings
std::atomic<bool> g_enabled{true};
// Presents so far (every one, also those of frames that DLSS frame generation adds: not a count of the game's frames).
std::atomic<uint64_t> g_presents{0};
namespace {
namespace fs = std::filesystem;
using ff7r::KeyPressed;
int g_toggle_key = 0;  // virtual-key code, 0 = none
bool g_log_stats = false;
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
int g_probe_key = 0;

// ---------------------------------------------------------------------------------------------
// Configuration

void SetEnabled(bool enabled) {
  g_enabled = enabled;
  g_part.WriteIniInt(L"Enabled", enabled ? 1 : 0);
  g_part.Log(reshade::log::level::info, enabled ? "Fix on." : "Fix off.");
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
  static bool probe_down = false, pre_exposure_down = false;
  if (KeyPressed(g_probe_key, probe_down) && npcmotion::dlss_probe::logging()) npcmotion::dlss_probe::Arm(120);
  PatchKeys();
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
    const auto pipelines = PipelineCount();
    // The texture bias is read from the View buffer, which only the DLSS hooks do.
    char bias_text[16] = "n/a";
    if (npcmotion::dlss_probe::enabled())
      snprintf(bias_text, sizeof(bias_text), "%.2f", npcmotion::dlss_probe::LatestViewValues().sampler_bias[1]);
    char line[360];
    snprintf(line, sizeof(line),
             "frame %llu (%.1f fps): %u skinned draws, %u not updated (%s), %u updated, %u already still, "
             "%u unresolved; %zu skinned pipelines; animation budget %s; texture bias %s",
             static_cast<unsigned long long>(frames), fps, stats.draws, stats.fixed, g_enabled ? "fixed" : "fix off",
             stats.updated, stats.same, stats.unresolved, pipelines, AnimationBudgetEnabled() ? "on" : "off",
             bias_text);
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

  PatchControls();
  if (const char* error = ReflectionError()) ImGui::TextWrapped("Not working: %s", error);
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

  if (const auto failures = ReflectionFailures())
    ImGui::TextWrapped("Shaders whose bone registers could not be read: %zu (see ReShade.log)", failures);

  if (ImGui::TreeNode("NPC Motion and DLSS diagnostics")) {
    uint64_t frames = 0;
    const Stats s = LastFrame(&frames);
    ImGui::Text("Last frame: %u skinned draws", s.draws);
    ImGui::Text("  %u not updated this frame (%s)", s.fixed, g_enabled ? "fixed" : "left stale, fix off");
    ImGui::Text("  %u updated, %u already without skinning motion", s.updated, s.same);
    if (s.unresolved != 0) ImGui::Text("  %u could not be looked up", s.unresolved);
    const auto pipelines = PipelineCount();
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
  ConfigurePatches();
  g_pre_exposure_key = g_part.ReadIniInt(L"PreExposureKey", VK_F4);
  npcmotion::dlss_fg::SetLogger(RrLog);
  SetMotionDispatchHooks();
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
  InitializeReflection();
}

void Load(HMODULE) {
  Initialize();
  ff7r::Layouts::RegisterEvents();
  npcmotion::DescriptorMirror::RegisterEvents();
  RegisterPatches();
  RegisterSkinPipelines();
  RegisterMotion();
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  UnregisterPatches();
  npcmotion::DescriptorMirror::UnregisterEvents();
  ff7r::Layouts::UnregisterEvents();
}

// Puts back what was changed in the game's memory, so that a later load finds the game's own values (PartsMain).
void Unloaded(bool process_ending) {
  if (process_ending) return;
  npcmotion::rr::Shutdown();
  npcmotion::dlss_fg::Shutdown();
  npcmotion::dlss_probe::Shutdown();
  RestorePatches();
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

}  // namespace npcmotion::runtime

using namespace npcmotion::runtime;
constinit const ff7r::PartEntry ff7r::parts::kNpcMotion{.part = &g_part,
                                                        .title = "NPC Motion",
                                                        .load = Load,
                                                        .unload = Unload,
                                                        .unloaded = Unloaded,
                                                        .overlay = OnOverlay,
                                                        .link = Link};
