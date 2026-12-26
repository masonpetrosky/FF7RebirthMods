// The on-screen label of what is ours and what the game's (docs/plan.md, stage 5, "Build 2 of the probes"; session 38:
// the user, unsure which ambient light was on, "Maybe we should add a mode that shows that"). With ShowState=1 in the
// ini, a small box in the top-left corner names, for each switch, ours or the game's and its key; and, while our scene
// does not fit the view (scene_fit.hpp: the pause menu), that the game's are on there whatever the switches say. Drawn
// through ReShade's overlay event, which ReShade's runtime is expected to run every frame while an add-on registers for
// it, its overlay closed or not (session 39 checks it in game); ReShade's own screenshots are taken before its overlay
// is drawn, so they should leave the label out.
// SPDX-License-Identifier: MIT

// Before reshade.hpp (addon_state.hpp): ReShade's Dear ImGui function table (reshade_overlay.hpp).
#define ImTextureID ImU64
#include <imgui.h>

#include "addon_state.hpp"
#include "scene_fit.hpp"

namespace ff7rt::addon {

namespace {

// A key's name on the label, from its virtual-key code.
std::string KeyName(int vk) {
  switch (vk) {
    case VK_INSERT:
      return "Insert";
    case VK_DELETE:
      return "Delete";
    case VK_HOME:
      return "Home";
    case VK_END:
      return "End";
    case VK_PRIOR:
      return "Page Up";
    case VK_NEXT:
      return "Page Down";
    case VK_PAUSE:
      return "Pause";
    case VK_SCROLL:
      return "Scroll Lock";
    case VK_OEM_4:
      return "[";
    case VK_OEM_5:
      return "\\";
    case VK_OEM_6:
      return "]";
    default:
      break;
  }
  if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
  if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, static_cast<char>(vk));
  return "key " + std::to_string(vk);
}

}  // namespace

void OnReshadeOverlay(effect_runtime*) {
  // Hide our overlay during swapchain frame capture so recorded frames stay clean.
  if (g_frame_capture.HideOverlay()) return;
  const std::string capture_status = g_frame_capture.StatusText();
  const bool show_state = g_show_state.load(std::memory_order_relaxed);
  if (!show_state && capture_status.empty()) return;
  const bool show_debug = show_state && g_show_debug_state.load(std::memory_order_relaxed);
  static const char* const kPresetNames[kQualities] = {"Low", "Medium", "High", "Ultra"};

  ImGui::SetNextWindowPos(ImVec2(16, 16), ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.75f);
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav |
                                 ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove;
  if (ImGui::Begin("##FF7RebirthRayTracingState", nullptr, flags)) {
    if (show_state && g_session_off) {
      // No present callback or hotkeys in this session. The panel still saves choices for the next launch.
      ImGui::TextUnformatted("Game lighting (DLSS Ray Reconstruction unavailable)");
    } else if (show_state && !show_debug) {
      std::string line = LightingName();
      ff7rt::scene_fit::Counts fit;
      if (!Profile().enabled) line += " off";
      else if (!LightingOn()) line += " waiting for Ray Reconstruction";
      else if (!Profile().Path() && !Profile().AnyEffect()) line += " off (no effects selected)";
      else if (Profile().Path() && (!PathTracedActive() || !OursRanLately(g_direct_ran_at)))
        line += " waiting for direct light";
      else if (!g_manager_ready || !g_screen_ready || !g_fit_ready || !ff7rt::scene_fit::Read(&fit) ||
               fit.verdict != 0 || !fit.points)
        line += " waiting for matching geometry";
      else if (GiOn() && !OursRanLately(g_gi_ran_at)) line += " (game global illumination)";
      else if (AoOn() && !OursRanLately(g_ao_ran_at)) line += " (game AO)";
      else if (ReflectionsOn() && !OursRanLately(g_reflections_ran_at)) line += " (game reflections)";
      else if (Profile().Path())
        line += Profile().Quality(lighting::kPathTracing) ? " on (Quality)" : " on (Performance)";
      else line += " on";
      if (g_toggle_key != 0) line += " [" + KeyName(g_toggle_key) + "]";
      ImGui::TextUnformatted(line.c_str());
    } else if (show_debug) {
      const char* sun = !g_screen_ready ? "not available" : SunOn() ? "ours" : "the game's";
      const char* local = !g_screen_ready      ? "not available"
                          : !LocalOn()         ? "the game's"
                          : g_local_unshadowed ? "ours (all)"
                                               : "ours";
      const char* ao = !g_screen_ready ? "not available" : AoOn() ? "ours" : "the game's";
      static const char* const kQualityLabels[kQualities] = {"ours (low)", "ours (medium)", "ours (high)",
                                                             "ours (ultra)"};
      const AmbientEngine engine = ActiveAmbientEngine();
      const char* ambient = !g_gi_ready || !g_probes_ready           ? "not available"
                            : !GiOn()                                ? "the game's"
                            : engine == AmbientEngine::kPathIndirect ? "ours (PathIndirect)"
                            : engine == AmbientEngine::kHybridRr     ? kQualityLabels[ActiveQuality()]
                                                                     : "ours (DDGI probes)";
      const char* reflections = !g_gi_ready || g_reflections_failed || g_specular_clones == 0 ? "not available"
                                : ReflectionsOn()                                             ? "ours"
                                                                                              : "the game's";
      ff7rt::scene_fit::Counts fit;
      const bool unfit = g_fit_ready && ff7rt::scene_fit::Read(&fit) && fit.verdict != 0;
      const bool any_ours = (g_screen_ready && (SunOn() || LocalOn() || AoOn())) || (g_gi_ready && NeedsProbes());

      ImGui::TextUnformatted(LightingOn()        ? "Ray tracing: ON"
                             : Profile().enabled ? "Ray tracing: waits for DLSS Ray Reconstruction"
                                                 : "Ray tracing: OFF");
      const int rows = 5;
      const char* whats[5] = {"Sun shadows", "Local shadows", "AO", "Ambient light", "Reflections"};
      const char* states[5] = {sun, local, ao, ambient, reflections};
      const int keys[5] = {g_sun_key, g_local_key, g_ao_key, g_gi_key, g_reflections_key};
      float what_width = 0, state_width = 0;
      for (int i = 0; i < rows; ++i) {
        what_width = std::max(what_width, ImGui::CalcTextSize(whats[i]).x);
        state_width = std::max(state_width, ImGui::CalcTextSize(states[i]).x);
      }
      const float gap = ImGui::GetFontSize();
      for (int i = 0; i < rows; ++i) {
        ImGui::TextUnformatted(whats[i]);
        ImGui::SameLine(what_width + gap);
        ImGui::TextUnformatted(states[i]);
        ImGui::SameLine(what_width + state_width + 2 * gap);
        ImGui::TextUnformatted(keys[i] != 0 ? KeyName(keys[i]).c_str() : "no key");
      }
      if (unfit && any_ours) ImGui::TextUnformatted("This view: the game's (our scene does not fit it)");
      if (g_face_shadows_key != 0 || g_face_shadows.load(std::memory_order_relaxed)) {
        std::string line =
            g_face_shadows.load(std::memory_order_relaxed) ? "Faces cast: yes (ours)" : "Faces cast: as the game (no)";
        if (g_face_shadows_key != 0) line += "   " + KeyName(g_face_shadows_key);
        ImGui::TextUnformatted(line.c_str());
      }
      if (g_rr_effects != 0 && g_rr_form.load(std::memory_order_relaxed)) {
        std::string line = "RR form:";
        if (g_rr_effects & kRrSun) line += " sun";
        if (g_rr_effects & kRrAo) line += " AO";
        if (g_rr_effects & kRrAmbient) line += " ambient";
        if (g_rr_effects & kRrReflections) line += " reflections";
        const uint32_t rr_hits = g_rr_hits.load(std::memory_order_relaxed);
        line += rr_hits <= 1 ? " (one bounce" : " (two bounces";
        if (g_bounce_cache.load(std::memory_order_relaxed)) line += " + bounce cache";
        if (g_bounce_cache_key != 0) line += " [" + KeyName(g_bounce_cache_key) + "]";
        line +=
            !(g_rr_effects & kRrAmbient) ? ")"
            : g_rr_character_on.load(std::memory_order_relaxed) && g_rr_character_reach > 0
                ? (g_rr_far_on.load(std::memory_order_relaxed) && g_rr_far_lookups.load(std::memory_order_relaxed) > 0
                       ? ", characters' open directions"
                       : ", characters' far field cached")
                : "";
        if (g_rr_effects & kRrAmbient)
          line += g_rr_contact.load(std::memory_order_relaxed) == 3   ? ", contact)"
                  : g_rr_contact.load(std::memory_order_relaxed) == 1 ? ", the environment's contact)"
                  : g_rr_contact.load(std::memory_order_relaxed) == 2 ? ", the characters' contact)"
                                                                      : ")";
        if (g_props_key != 0)
          line += std::string(g_props_as_environment.load(std::memory_order_relaxed) ? ", props as the environment"
                                                                                     : ", props as the characters") +
                  " [" + KeyName(g_props_key) + "]";
        if (g_glossy_form_key != 0)
          line += std::string(", glossy reflections ") +
                  GlossyFormName(g_rr_glossy_form.load(std::memory_order_relaxed)) + " [" + KeyName(g_glossy_form_key) +
                  "]";
        if (g_rr_form_key != 0) line += "   " + KeyName(g_rr_form_key);
        ImGui::TextUnformatted(line.c_str());
      } else if (g_rr_effects != 0 && g_rr_form_key != 0) {
        ImGui::TextUnformatted(("RR form: off (today's)   " + KeyName(g_rr_form_key)).c_str());
      }
      if (Profile().Path() || g_path_traced_key != 0) {
        std::string pt = std::string("PathTraced direct: ") + (PathTracedActive() ? "ON (ReSTIR DI + sun)" : "OFF");
        if (g_path_traced_key != 0) pt += "   " + KeyName(g_path_traced_key);
        pt += std::string("   |   Preset: ") + kPresetNames[ActiveQuality()];
        if (g_quality_key != 0) pt += " [" + KeyName(g_quality_key) + "]";
        ImGui::TextUnformatted(pt.c_str());
      }
    }
    if (!capture_status.empty()) ImGui::TextUnformatted(capture_status.c_str());
    else if (show_debug && g_capture_key != 0)
      ImGui::TextUnformatted(("Frame capture: ready   " + KeyName(g_capture_key)).c_str());
  }
  ImGui::End();
}

void DrawSettings(effect_runtime*) {
  using namespace lighting;
  auto before = g_requested.load();
  auto p = before;
  const float width = ImGui::GetContentRegionAvail().x;
  const float preset_width = ImGui::CalcTextSize("Performance").x + ImGui::GetFrameHeight() * 1.8f;
  const float left = ImGui::GetCursorPosX();
  // Keep preset and label together on wide displays, including when ReShade's
  // add-on panel is undocked. Stack the combo below its label on narrow panels.
  const float column = ImGui::CalcTextSize("Shadows (local only)").x + 3 * ImGui::GetFrameHeight();
  const auto preset = [&](Effect bit, const char* id, bool available, const char* help) {
    if (width >= preset_width + column) ImGui::SameLine(left + column);
    ImGui::BeginDisabled(!available);
    ImGui::SetNextItemWidth(std::min(width, preset_width));
    int quality = p.Quality(bit) ? 1 : 0;
    if (ImGui::Combo(id, &quality, "Performance\0Quality\0")) p.SetQuality(bit, quality == 1);
    ImGui::SetItemTooltip("%s", help);
    ImGui::EndDisabled();
  };
  const auto mode = [&](Mode choice, const char* label, const char* help) {
    bool on = p.Selected(choice);
    if (ImGui::Checkbox(label, &on)) p.Select(choice, on);
    ImGui::SetItemTooltip("%s", help);
  };
  const auto option = [&](Effect bit, const char* label, const char* help, const char* quality_help) {
    ImGui::PushID(label);
    bool on = p.Checked(bit);
    if (ImGui::Checkbox(label, &on)) p.Check(bit, on);
    ImGui::SetItemTooltip("%s", help);
    preset(bit, "##quality", on, quality_help);
    ImGui::PopID();
  };

  const auto adjust = [&](const char* label, const wchar_t* key, std::atomic<float>& value, float low, float high,
                          const char* format, const char* tip) {
    float v = value.load(std::memory_order_relaxed);
    ImGui::SetNextItemWidth(std::max(
        1.0f,
        std::min(column, ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x - ImGui::GetFrameHeight())));
    if (ImGui::SliderFloat(label, &v, low, high, format, ImGuiSliderFlags_AlwaysClamp))
      value.store(v, std::memory_order_relaxed);
    if (ImGui::IsItemDeactivatedAfterEdit()) g_part.SaveIniString(key, std::to_wstring(v).c_str());
    ImGui::SetItemTooltip("%s", tip);
  };

  mode(Mode::kRay, "Ray tracing", "Choose individual effects. Turning this on switches off path tracing.");
  mode(Mode::kPath, "Path tracing", "Trace direct and indirect light together. Your ray tracing settings are kept.");
  preset(kPathTracing, "##path_quality", p.Selected(Mode::kPath),
         "Quality traces four diffuse rays on scenery, samples more glossy surfaces and improves direct highlights.");
  ImGui::BeginDisabled(!p.enabled || (!p.Path() && !p.Checked(kGi) && !p.Checked(kReflections)));
  adjust("Bounced light", L"BouncedLight", g_bounced_light, kLeastBounced, kMostBounced, "%.2fx",
         "Raise this if places away from windows and lamps are too dark for you. Sunlight, lamps and clear reflections "
         "stay as they are. With ray tracing it needs global illumination or reflections.");
  ImGui::EndDisabled();
  ImGui::Separator();
  ImGui::BeginDisabled(!p.Selected(Mode::kRay));
  option(kGi, "Global illumination",
         "Trace the light that comes in through windows and doorways and bounces off surfaces. Stronger contrast than "
         "the game's own.",
         "Quality doubles the diffuse samples to two on scenery and four on skin and eyes.");
  option(kReflections, "Reflections", "Trace opaque surfaces and water, including objects outside the picture.",
         "Quality takes two independent samples on smooth scenery and four on glossy characters.");
  const auto shadows = p.Checked(kSun) == p.Checked(kLocal) ? "Shadows"
                       : p.Checked(kSun)                    ? "Shadows (sun only)"
                                                            : "Shadows (local only)";
  option(kShadows, shadows, "Trace the sun and local lights that already cast shadows.",
         "Quality samples the area of each light twice per pixel for steadier soft edges.");
  const bool own_ao = p.Checked(kGi) && p.Checked(kReflections);  // (addon_state.hpp, AmbientTraced)
  ImGui::BeginDisabled(own_ao);
  option(kAo, "Ambient occlusion",
         own_ao ? "Global illumination and reflections together do this already. Kept for when one of them is off."
                : "Shade creases and the places where objects meet.",
         "Quality traces two rays per pixel. Performance traces one.");
  if (p.Checked(kAo) && ImGui::TreeNode("AO settings")) {
    adjust("Strength", L"AoStrength", g_ao_strength, 0.0f, 1.0f, "%.2f",
           "Lower this to lighten shaded areas. Turn off ambient occlusion to restore the game's AO.");
    adjust("Radius", L"AoRadius", g_ao_radius, 10.0f, 500.0f, "%.0f cm",
           "How far nearby objects cast occlusion. Long distances can darken entire rooms.");
    if (ImGui::Button("Reset AO settings")) {
      g_ao_strength = kDefaultAoStrength;
      g_ao_radius = kDefaultAoRadius;
      p.SetQuality(kAo, false);
      g_part.SaveIniString(L"AoStrength", std::to_wstring(kDefaultAoStrength).c_str());
      g_part.SaveIniString(L"AoRadius", std::to_wstring(kDefaultAoRadius).c_str());
    }
    ImGui::TreePop();
  }
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  if (before != p && g_requested.compare_exchange_strong(before, p)) {
    SaveChanges(before, p,
                [](const wchar_t* key, int value) { g_part.SaveIniString(key, std::to_wstring(value).c_str()); });
  }
  if (g_session_off || (LightingWanted() && g_rr_missing)) {
    auto why = RrMissingWhy();
    if (!why.empty() && why.back() != '.') why += '.';
    ImGui::TextWrapped("Game lighting active. DLSS Ray Reconstruction required.%s%s", why.empty() ? "" : " ",
                       why.c_str());
  } else if (p.Selected(Mode::kRay) && !p.AnyEffect()) {
    ImGui::TextWrapped("Game lighting active. Select an effect above.");
  } else if (p.enabled && ((g_direct_failed && p.Path()) || (g_reflections_failed && p.Uses(kReflections)))) {
    ImGui::TextWrapped("Some lighting passes are unavailable. See ReShade.log for details.");
  }
  ImGui::Separator();
  if (g_session_off) ImGui::TextWrapped("Your lighting choices are saved for the next launch.");
  else if (g_toggle_key != 0)
    ImGui::TextWrapped("In game, %s toggles %s for this session.", KeyName(g_toggle_key).c_str(),
                       p.Path() ? "path tracing" : "ray tracing");
  bool show_state = g_show_state.load(std::memory_order_relaxed);
  if (ImGui::Checkbox("Show lighting status", &show_state)) {
    g_show_state.store(show_state, std::memory_order_relaxed);
    g_part.SaveIniString(L"ShowState", show_state ? L"1" : L"0");
  }
  ImGui::SetItemTooltip("Show the current mode and any fallback in the top-left corner.");
}

}  // namespace ff7rt::addon
