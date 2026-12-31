// Animation budget, jitter, texture bias and resolution menu. Restore changes in reverse order at unload.
// SPDX-License-Identifier: MIT

#include <windows.h>
#include <d3d12.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

#include "common/game_code.hpp"
#include "common/key_name.hpp"
#include "dlss_probe.hpp"
#include "motion_runtime.hpp"
#include "ray_reconstruction.hpp"
#include "resolution_menu.hpp"
#include "texture_bias_code.hpp"

using namespace reshade::api;

namespace npcmotion::runtime {
namespace {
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

using ff7r::KeyPressed;
namespace code = ff7r::game_code;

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
  const auto find = [](const wchar_t* name) -> int32_t* {
    auto* value = static_cast<int32_t*>(code::FindVariableRef(code::GameImage(), name));
    return value && *value >= 0 && *value <= 100000 ? value : nullptr;
  };
  auto* normal = find(L"a.Budget.MaxInterpolatedComponents");
  auto* fast = find(L"a.BudgetFor60FPS.MaxInterpolatedComponents");
  if (normal && fast) {
    const auto before = *normal, before60 = *fast;
    Remember(normal);
    Remember(fast);
    *normal = *fast = g_interpolated_characters;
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

}  // namespace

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

namespace {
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

}  // namespace

void ConfigurePatches() {
  g_animation_budget = g_part.ReadIniInt(L"AnimationBudget", 1);
  g_interpolated_characters = g_part.ReadIniInt(L"InterpolatedCharacters", 64);
  g_jitter_phases = g_part.ReadIniInt(L"JitterPhases", 32);
  g_jitter_key = g_part.ReadIniInt(L"JitterKey", VK_F5);
  g_extra_mip_bias = std::clamp(g_part.ReadIniFloat(L"ExtraMipBias", 0.0f), -2.0f, 0.0f);  // 0: the game's bias
  g_mip_bias_key = g_part.ReadIniInt(L"MipBiasKey", VK_END);
  g_balanced_step = g_part.ReadIniInt(L"BalancedStep", 1) != 0;
}

void RegisterPatches() {
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
}

void UnregisterPatches() {
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
}

void RestorePatches() {
  RestoreBiasStores();
  RestoreMenuSteps();
  if (g_size_held.exchange(false)) g_most_size[1] = g_most_size[0];
  RestoreGameValues();
}

bool AnimationBudgetEnabled() {
  return g_animation_budget != 0;
}

void PatchKeys() {
  static bool jitter_down = false, mip_bias_down = false;
  if (KeyPressed(g_jitter_key, jitter_down)) SetJitterPhases(!g_jitter_on);
  if (KeyPressed(g_mip_bias_key, mip_bias_down)) SetMipBias(!g_mip_bias_on);
}

void PatchControls() {
  ImGui::Spacing();
  ImGui::TextWrapped("Animation budget: %s", g_budget_status.c_str());
  ImGui::SetItemTooltip("AnimationBudget in the INI takes effect at the next start.");
  ImGui::TextWrapped("Dynamic resolution limits in the graphics options: %s", g_menu_status.c_str());
  ImGui::SetItemTooltip(
      "BalancedStep in the ini adds 58%% at startup. Setting both limits to 58%% gives DLSS Balanced\n"
      "(1/1.7 of the output size per axis).");
  if (g_size_held)
    ImGui::TextWrapped("Render size: held at the lower limit (%g%%) while Ray Reconstruction is on", g_least_size[1]);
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
    ImGui::SliderFloat("Extra mip bias", &pending, -2.0f, 0.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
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
}

}  // namespace npcmotion::runtime
