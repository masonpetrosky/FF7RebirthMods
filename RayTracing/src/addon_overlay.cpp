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
    if (show_state && !show_debug) {
      std::string line = LightingName();
      ff7rt::scene_fit::Counts fit;
      if (g_session_off) line += " off (no DLSS Ray Reconstruction)";
      else if (!g_lighting_enabled) line += " off";
      else if (!LightingOn()) line += " waiting for Ray Reconstruction";
      else if (!g_manager_ready || !g_screen_ready || !g_fit_ready || !ff7rt::scene_fit::Read(&fit) ||
               fit.verdict != 0 || !fit.points)
        line += " waiting for matching geometry";
      else if (!g_experimental_lighting && !SunOn() && !LocalOn() && !AoOn()) line += " off";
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
                            : engine == AmbientEngine::kHybridRr ? kQualityLabels[g_ambient_quality.load() % kQualities]
                                                                 : "ours (DDGI probes)";
      const bool reflections_row = g_gi_enabled && g_reflections_enabled;
      const char* reflections = !g_gi_ready || g_reflections_failed || g_specular_clones == 0 ? "not available"
                                : GiOn() && ReflectionsOn()                                   ? "ours"
                                                                                              : "the game's";
      ff7rt::scene_fit::Counts fit;
      const bool unfit = g_fit_ready && ff7rt::scene_fit::Read(&fit) && fit.verdict != 0;
      const bool any_ours = (g_screen_ready && (SunOn() || LocalOn() || AoOn())) || (g_gi_ready && GiOn());

      ImGui::TextUnformatted(LightingOn() ? "Ray tracing: ON"
                             : g_lighting_enabled.load(std::memory_order_relaxed)
                                 ? "Ray tracing: waits for DLSS Ray Reconstruction"
                                 : "Ray tracing: OFF");
      const int rows = g_gi_enabled ? (reflections_row ? 5 : 4) : 3;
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
          line += std::string(g_rr_floor.load(std::memory_order_relaxed) ? ", the bake's level" : "") +
                  (g_rr_contact.load(std::memory_order_relaxed) == 3   ? ", contact)"
                   : g_rr_contact.load(std::memory_order_relaxed) == 1 ? ", the environment's contact)"
                   : g_rr_contact.load(std::memory_order_relaxed) == 2 ? ", the characters' contact)"
                                                                       : ")");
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
      if (g_path_traced.load(std::memory_order_relaxed) || g_path_traced_key != 0) {
        std::string pt = std::string("PathTraced direct: ") + (PathTracedActive() ? "ON (ReSTIR DI + sun)" : "OFF");
        if (g_path_traced_key != 0) pt += "   " + KeyName(g_path_traced_key);
        pt += std::string("   |   Preset: ") + kPresetNames[g_ambient_quality.load() % kQualities];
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
  bool enabled = g_lighting_enabled.load(std::memory_order_relaxed);
  if (ImGui::Checkbox(LightingName(), &enabled)) {
    g_lighting_enabled.store(enabled, std::memory_order_relaxed);
    SceneOnForOurs();
    g_part.WriteIniInt(L"Enabled", enabled ? 1 : 0);
    g_part.Log(reshade::log::level::info,
               enabled ? "Ray tracing requested." : "Ray tracing: OFF (the game's lighting).");
  }
  ImGui::SetItemTooltip("%s", g_experimental_lighting ? "Switches experimental lighting on and off."
                                                      : "Switches shadows and ambient occlusion together. The game "
                                                        "keeps its own lighting, reflections and water.");
  if (g_toggle_key != 0) {
    ImGui::SameLine();
    ImGui::TextDisabled("[%s]", KeyName(g_toggle_key).c_str());
  }
  if (!g_experimental_lighting) {
    const auto option = [](const char* label, const wchar_t* key, std::atomic<bool>& value) {
      bool on = value.load(std::memory_order_relaxed);
      if (ImGui::Checkbox(label, &on)) {
        value = on;
        g_part.WriteIniInt(key, on ? 1 : 0);
        SceneOnForOurs();
      }
    };
    ImGui::BeginDisabled(!enabled || g_session_off);
    option("Sun shadows", L"SunShadows", g_sun_enabled);
    option("Local light shadows", L"LocalShadows", g_local_enabled);
    ImGui::SetItemTooltip("Only lights that already have shadows in the game.");
    option("Ambient occlusion", L"RtAo", g_ao_enabled);
    if (g_ao_enabled.load(std::memory_order_relaxed) && ImGui::TreeNode("AO settings")) {
      // Preview while dragging. Persist the final value once the user releases the control.
      const auto adjust = [](const char* label, const wchar_t* key, std::atomic<float>& value, float low, float high,
                             const char* format, const char* tip) {
        float v = value.load(std::memory_order_relaxed);
        if (ImGui::SliderFloat(label, &v, low, high, format, ImGuiSliderFlags_AlwaysClamp))
          value.store(v, std::memory_order_relaxed);
        if (ImGui::IsItemDeactivatedAfterEdit()) g_part.WriteIniFloat(key, value.load(std::memory_order_relaxed));
        ImGui::SetItemTooltip("%s", tip);
      };
      adjust("Strength", L"AoStrength", g_ao_strength, 0.0f, 1.0f, "%.2f",
             "Lower this to lighten shaded areas. Turn off Ambient occlusion to restore the game's AO.");
      adjust("Radius", L"AoRadius", g_ao_radius, 10.0f, 500.0f, "%.0f cm",
             "How far nearby objects cast occlusion. Long distances can darken entire rooms.");
      if (RrForm(kRrAo)) {
        int rays = static_cast<int>(g_rr_ao_rays.load(std::memory_order_relaxed));
        if (ImGui::SliderInt("Rays per pixel", &rays, 1, 4, "%d", ImGuiSliderFlags_AlwaysClamp))
          g_rr_ao_rays.store(static_cast<uint32_t>(rays), std::memory_order_relaxed);
        if (ImGui::IsItemDeactivatedAfterEdit())
          g_part.WriteIniInt(L"RrAoRays", static_cast<int>(g_rr_ao_rays.load(std::memory_order_relaxed)));
        ImGui::SetItemTooltip("One ray per pixel per frame by default. Extra rays increase GPU time.");
      }
      if (ImGui::Button("Reset AO settings")) {
        g_ao_strength = kDefaultAoStrength;
        g_ao_radius = kDefaultAoRadius;
        g_rr_ao_rays = 1;
        g_part.WriteIniFloat(L"AoStrength", kDefaultAoStrength);
        g_part.WriteIniFloat(L"AoRadius", kDefaultAoRadius);
        g_part.WriteIniInt(L"RrAoRays", 1);
      }
      ImGui::TreePop();
    }
    ImGui::EndDisabled();
  }
  if (g_session_off) {
    ImGui::TextWrapped("Off this session, the game's lighting in its place: %s.", RrMissingWhy().c_str());
  } else if (enabled && g_rr_missing.load(std::memory_order_relaxed)) {  // our lighting is noise without it
    const std::string why = RrMissingWhy();
    ImGui::TextWrapped("Waits for DLSS Ray Reconstruction (NPC Motion), the game's lighting meanwhile%s%s.",
                       why.empty() ? "" : ": ", why.c_str());
  }
  bool show_state = g_show_state.load(std::memory_order_relaxed);
  if (ImGui::Checkbox("Show top-left status label", &show_state)) {
    g_show_state.store(show_state, std::memory_order_relaxed);
    g_part.WriteIniInt(L"ShowState", show_state ? 1 : 0);
  }
  ImGui::SetItemTooltip("Shows the lighting state and any fallback in the top-left corner.");
}

}  // namespace ff7rt::addon
