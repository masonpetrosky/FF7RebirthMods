// SPDX-License-Identifier: MIT
#include "addon/addon_runtime.hpp"
#include "build_info.h"

namespace ff7rt::addon {

std::string LightingDescription(lighting::Profile p) {
  using namespace lighting;
  const auto preset = [&](Effect bit) -> const char* { return p.Quality(bit) ? "Quality" : "Performance"; };
  if (!p.enabled) return "game lighting";
  if (p.Path()) return std::string("Path tracing, ") + preset(kPathTracing);
  std::string result = "Ray tracing";
  const auto add = [&](Effect bit, const char* label) {
    result += std::string(", ") + label + " " + (p.Uses(bit) ? preset(bit) : "off");
  };
  add(kGi, "GI");
  add(kReflections, "reflections");
  if (p.Checked(kSun) != p.Checked(kLocal)) {
    add(kSun, "sun shadows");
    add(kLocal, "local shadows");
  } else add(kShadows, "shadows");
  add(kAo, "AO");
  return result;
}

// Apply the whole profile before planning the next frame.
std::string ReadIniUtf8(const wchar_t* key) {
  const std::wstring text = g_part.ReadIniString(key, L"");
  if (text.empty()) return {};
  const int n = static_cast<int>(text.size());
  const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), n, nullptr, 0, nullptr, nullptr);
  if (bytes <= 0) return {};
  std::string out(static_cast<size_t>(bytes), '\0');
  WideCharToMultiByte(CP_UTF8, 0, text.data(), n, out.data(), bytes, nullptr, nullptr);
  return out;
}

void RuntimeSettings::Initialize() {
  std::string reflection_error;
  const fs::path& dir = g_part.folder;
  const auto profile = lighting::ReadProfile(g_part);
  g_profiles.Initialize(profile);
  g_show_debug_state = g_part.ReadIniInt(L"ShowDebugState", 0) != 0;
  g_diagnostics = g_show_debug_state && g_part.ReadIniInt(L"ExperimentalLighting", 0) == 1;
  log_seconds = std::max(1, g_part.ReadIniInt(L"LogSeconds", 10));
  g_lamp_log = g_part.ReadIniInt(L"LampLog", 0);
  g_bounce_test = static_cast<uint32_t>(g_part.ReadIniInt(L"BounceTest", 0)) & kBounceTestBits;
  // Ignore legacy SceneryPairs values in player INIs. A capture can still opt into the old shader.
  g_scenery_pairs = probes::kDefaultSceneryPairs;
  capture_enabled = g_part.ReadIniInt(L"Capture", 1) != 0;
  capture.copies_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CopiesMB", 128), 16, 2048));
  capture.work_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"WorkMB", 128), 16, 2048));
  capture.soup_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"SoupMB", 0), 0, 4000));
  capture.blas_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasMB", 0), 0, 4000));
  capture.scratch_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"ScratchMB", 128), 16, 2048));
  capture.check_step = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CheckStep", 4), 1, 64));
  dump_folder = g_part.ReadIniString(L"DumpFolder", L"");
  capture.check_image = !dump_folder.empty();
  capture.grass_lod = g_part.ReadIniInt(L"GrassLod", 1) != 0;
  capture.native_vegetation = g_part.ReadIniInt(L"NativeVegetation", 1) != 0;
  capture.survey_every = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"SurveyEvery", 5), 1, 600));
  capture.rebuild_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RebuildFrames", 20), 0, 100000));
  capture.max_rebuilding = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"MaxRebuilding", 8), 1, 64));
  capture.coarsen_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CoarsenFrames", 1800), 0, 1000000));
  capture.stuck_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"StuckFrames", 300), 10, 100000));
  capture.blas_builds_per_frame =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasBuildsPerFrame", 64), 1, 100000));
  // An explicit frame limit also applies on camera cuts.
  capture.blas_builds_on_cut =
      g_part.ReadIniString(L"BlasBuildsPerFrame", L"").empty() ? 96u : capture.blas_builds_per_frame;
  capture.blas_triangles_per_frame =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasTrianglesPerFrame", 1 << 19), 1024, 1 << 28));
  capture.mask_slots = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"MaskSlots", 2048), 64, 4096));
  capture.albedo_tiles = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"AlbedoTiles", 4096), 64, 16384));
  capture.albedo_sections = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"AlbedoSections", 16384), 64, 65536));
  // Master ON/OFF switch for all our ray-traced lighting (Enabled=1, ToggleKey=F2 by default).
  g_require_rr = !g_diagnostics || g_part.ReadIniInt(L"RequireRayReconstruction", 1) != 0;
  g_toggle_key = std::clamp(g_part.ReadIniInt(L"ToggleKey", VK_F2), 0, 255);
  // Stage 2 and 3: the scene every frame, for our sun shadows, local-light shadows, and AO.
  g_local_key = std::clamp(g_part.ReadIniInt(L"LocalShadowsKey", 0), 0, 255);
  g_face_shadows = g_part.ReadIniInt(L"FaceShadows", 0) != 0;
  g_face_shadows_key = std::clamp(g_part.ReadIniInt(L"FaceShadowsKey", 0), 0, 255);
  g_local_unshadowed = g_diagnostics && g_part.ReadIniInt(L"LocalShadowsUnshadowed", 0) != 0;
  g_local_clearance = std::clamp(g_part.ReadIniFloat(L"LocalShadowsClearance", 0.0f), 0.0f, 100.0f);
  g_local_unshadowed_clearance =
      std::clamp(g_part.ReadIniFloat(L"LocalShadowsUnshadowedClearance", 25.0f), 0.0f, 100.0f);
  g_local_sure_light = std::clamp(g_part.ReadIniFloat(L"LocalShadowsSureLight", g_local_sure_light), 0.0f, 10.0f);
  g_local_unshadowed_min_radius =
      std::clamp(g_part.ReadIniFloat(L"LocalShadowsUnshadowedMinRadius", 250.0f), 0.0f, 5000.0f);
  g_local_unshadowed_max_dist =
      std::clamp(g_part.ReadIniFloat(L"LocalShadowsUnshadowedMaxDist", 10000.0f), 100.0f, 20000.0f);
  g_local_unshadowed_max_count =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"LocalShadowsUnshadowedMaxCount", 32), 0, 128));
  g_local_unshadowed_max_screens =
      std::clamp(g_part.ReadIniFloat(L"LocalShadowsUnshadowedMaxScreens", 8.0f), 0.0f, 64.0f);
  g_gi_key = std::clamp(g_part.ReadIniInt(L"GiKey", 0), 0, 255);
  if (g_gi_key == g_toggle_key) g_gi_key = 0;
  if (g_diagnostics)
    g_ambient_quality = static_cast<uint32_t>(
        std::clamp(g_part.ReadIniInt(L"AmbientQuality", kQualities), 0, static_cast<int>(kQualities)));
  g_quality_key = std::clamp(g_part.ReadIniInt(L"AmbientQualityKey", 0), 0, 255);
  g_probe_settings.rays =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"ProbeRays", static_cast<int>(g_probe_settings.rays)), 16,
                                       static_cast<int>(ff7rt::probes::kMaxRays)));
  g_probes_ao_spacing = std::clamp(g_part.ReadIniFloat(L"ProbesAoSpacing", 1.0f), 0.1f, 4.0f);
  g_probes_lamps =
      g_part.ReadIniInt(L"ProbesLamps", 1) != 0;  // on by default since session 44 (docs/plan.md, lamps build 5)
  g_probe_settings.adaptive_hysteresis = g_part.ReadIniInt(L"ProbesAdaptive", 1) != 0;  // probes build 7
  // Build 65's test: 1 = the lamps copied into video memory even with a GPU upload heap, 2 = read in system memory
  // (build 45); 0 (the default) = the device decides. Read at the probes' start (the next game start).
  g_lamps_memory = std::clamp(g_part.ReadIniInt(L"LampsMemory", 0), 0, 2);
  ff7rt::probes::SetLampsMemory(g_lamps_memory == 1   ? ff7rt::probes::LampsMemory::kCopied
                                : g_lamps_memory == 2 ? ff7rt::probes::LampsMemory::kSystem
                                                      : ff7rt::probes::LampsMemory::kAuto);
  capture.frame_scene = true;
  capture.character_rebuild_frames =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CharacterRebuildFrames", 64), 1, 100000));
  gpu_crash_report = std::clamp(g_part.ReadIniInt(L"GpuCrashReport", 1), 0, 2);
  const auto inspect_mode = g_part.ReadIniInt(L"InspectMeshViews", 0);
  // Mode 10 traces the caster image against the animated lighting scene.
  // Like mode 9 it also needs the wind descriptor snapshots.
  capture.caster_image = inspect_mode == 6 || inspect_mode == 10;
  capture.vegetation_image =
      capture.check_image && !capture.caster_image && g_part.ReadIniInt(L"CheckVegetation", 0) != 0;
  g_inspect_views = inspect_mode != 0 && inspect_mode != 6;
  capture.pause_when_off = !g_diagnostics && !g_inspect_views;
  capture.owned_uv = inspect_mode == 2;
  g_trace_transfers = inspect_mode == 3;
  capture.wind_probe = inspect_mode == 5;
  capture.wind_refit = inspect_mode == 12;
  capture.wind_shared = inspect_mode == 11 || capture.wind_refit;
  capture.wind_pose = inspect_mode == 9 || inspect_mode == 10 || capture.wind_shared;
  capture.wind_map = inspect_mode == 8 || capture.wind_pose;
  capture.wind_cache = inspect_mode == 7 || capture.wind_map;
  g_foliage_wind = capture.foliage_wind = inspect_mode == 0 && g_part.ReadIniInt(L"FoliageWind", 1) != 0;
  g_wind_views = inspect_mode == 4 || capture.wind_probe || capture.wind_cache;
  capture.wind_views = g_wind_views ? &g_mesh_registry : nullptr;
  capture.inspect_views = g_inspect_views && !capture.wind_views ? &g_mesh_registry : nullptr;
  // Legacy test keys are opt-in. F2 toggles the selected renderer for this session.
  g_sun_key = std::clamp(g_part.ReadIniInt(L"SunShadowsKey", 0), 0, 255);
  g_ao_key = std::clamp(g_part.ReadIniInt(L"RtAoKey", 0), 0, 255);
  g_show_state = g_part.ReadIniInt(L"ShowState", 0) != 0;
  g_glossy_motion_log = g_part.ReadIniInt(L"GlossyMotionLog", 0) != 0;
  // The game's passes that ours replace, under our scene's fit predicate where ours run; 0, the game's always drawn.
  g_skip_ssr = g_skip_ao = g_skip_sun_projection = g_part.ReadIniInt(L"SkipGamePasses", 1) != 0;
  g_reflections_key = std::clamp(g_part.ReadIniInt(L"ReflectionsKey", 0), 0, 255);
  // Old shadow-only INIs had RrFormEffects=3. GI and reflections always need their RR variants.
  g_rr_effects = g_diagnostics ? static_cast<uint32_t>(g_part.ReadIniInt(L"RrFormEffects", kRrAll)) & kRrAll : kRrAll;
  g_rr_form = !g_diagnostics || g_part.ReadIniInt(L"RrForm", 1) != 0;
  g_rr_form_key = std::clamp(g_part.ReadIniInt(L"RrFormKey", 0), 0, 255);
  g_rr_hits = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrFormHits", 1), 1, 2));
  g_bounce_cache = g_part.ReadIniInt(L"BounceCache", 1) != 0;
  g_rr_character_hits = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrCharacterHits", 2), 1, 2));
  g_bounce_cache_key = std::clamp(g_part.ReadIniInt(L"BounceCacheKey", 0), 0, 255);
  g_props_as_environment = g_part.ReadIniInt(L"PropsAsEnvironment", 1) != 0;
  g_props_key = std::clamp(g_part.ReadIniInt(L"PropsKey", 0), 0, 255);
  g_rr_glossy_form = std::clamp(g_part.ReadIniInt(L"RrGlossyForm", 0), 0, 3);
  g_glossy_form_key = std::clamp(g_part.ReadIniInt(L"GlossyFormKey", 0), 0, 255);
  g_rr_rough_one_hit = g_part.ReadIniInt(L"RrRoughOneHit", 1) != 0;
  g_rr_ao_rays = g_diagnostics ? static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrAoRays", 0), 0, 16)) : 0;
  g_emissive_reflections = g_part.ReadIniInt(L"EmissiveReflections", 1) != 0;
  g_emissive_k = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"EmissiveReflectionsCap", 0), 0, 255));
  g_rr_character_rays = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrCharacterRays", 3), 1, 15));
  g_rr_character_reach = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrCharacterReach", 3), 0, 7));
  g_rr_character_key = std::clamp(g_part.ReadIniInt(L"RrCharacterKey", 0), 0, 255);
  g_rr_far_lookups = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrCharacterFarLookups", 12), 0, 60) / 4 * 4);
  g_rr_open_tests = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrCharacterOpenTests", 0), 0, 60) / 4 * 4);
  g_rr_far_key = std::clamp(g_part.ReadIniInt(L"RrFarKey", 0), 0, 255);
  g_rr_contact = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrFormContact", 3), 0, 3));
  g_rr_detail = g_part.ReadIniInt(L"RrFormDetail", 0) != 0;
  g_rr_detail_key = std::clamp(g_part.ReadIniInt(L"RrDetailKey", 0), 0, 255);
  g_rr_detail_normal = std::clamp(g_part.ReadIniFloat(L"RrDetailNormal", 0.95f), 0.01f, 1.0f);
  g_rr_detail_rays = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RrDetailRays", 2), 0, 15));
  g_rr_detail_view_key = std::clamp(g_part.ReadIniInt(L"RrDetailViewKey", 0), 0, 255);
  g_path_traced_key = std::clamp(g_part.ReadIniInt(L"PathTracedKey", 0), 0, 255);
  if (g_path_traced_key == g_toggle_key) g_path_traced_key = 0;
  g_capture_key = std::clamp(g_part.ReadIniInt(L"CaptureKey", 0), 0, 255);
  // Old test installs bound e.g. F1 to change the sample count. None of
  // those keys can silently defeat the presets.
  if (!g_diagnostics) {
    g_path_traced_key = g_quality_key = g_rr_form_key = g_rr_character_key = g_rr_far_key = 0;
    g_rr_detail_view_key = g_rr_detail_key = g_bounce_cache_key = g_props_key = g_glossy_form_key = 0;
    g_face_shadows_key = 0;
  }
  for (int* key : {&g_sun_key, &g_local_key, &g_ao_key, &g_reflections_key, &g_capture_key})
    if (*key == g_toggle_key) *key = 0;
  g_capture_sequence = ReadIniUtf8(L"CaptureSequence");
  g_unfit_snapshots = std::clamp(g_part.ReadIniInt(L"UnfitSnapshots", 0), 0, 999);
  g_normal_bias = std::clamp(g_part.ReadIniFloat(L"NormalBias", 2.0f), 0.0f, 50.0f);
  g_normal_scale = std::clamp(g_part.ReadIniFloat(L"NormalScale", 0.002f), 0.0f, 0.1f);
  g_light_bias = std::clamp(g_part.ReadIniFloat(L"LightBias", 1.0f), 0.0f, 50.0f);
  g_hair_bias = std::clamp(g_part.ReadIniFloat(L"HairBias", ff7rt::kHairStart), 0.0f, ff7rt::kHairMost);
  g_hair_lets = std::clamp(g_part.ReadIniFloat(L"HairLayerLight", ff7rt::kHairLets), 0.0f, 1.0f);
  g_ao_rays = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"AoRays", 2), 1, 64));
  g_ao_radius = std::clamp(g_part.ReadIniFloat(L"AoRadius", kDefaultAoRadius), 10.0f, 5000.0f);
  g_ao_normal_bias = std::clamp(g_part.ReadIniFloat(L"AoNormalBias", ff7rt::screen::kDefaultAoBias), 0.0f, 50.0f);
  g_ao_normal_scale = std::clamp(g_part.ReadIniFloat(L"AoNormalScale", ff7rt::screen::kDefaultAoScale), 0.0f, 0.1f);
  g_ao_strength = std::clamp(g_part.ReadIniFloat(L"AoStrength", kDefaultAoStrength), 0.0f, 1.0f);
  g_ao_power = std::clamp(g_part.ReadIniFloat(L"AoPower", 1.0f), 0.1f, 8.0f);
  g_bounced_light = std::clamp(g_part.ReadIniFloat(L"BouncedLight", 1.0f), kLeastBounced, kMostBounced);
  // What our parts ask of the game's shaders, kept from one game start to the next (common/dxc.hpp).
  if (const std::string kept = ff7r::KeepAnswers(g_part.files); !kept.empty())
    g_part.Log(reshade::log::level::info, kept);
  // NPC Motion and the Vegetation and Hair Fix ship dxcompiler.dll in their folders.
  const fs::path dll_dirs[] = {g_part.files, dir / "FF7RebirthRayTracing", dir / "FF7RebirthNpcMotion",
                               dir / "FF7RebirthVegetationAndHairFix"};
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &reflection_error)) {
    char sun[512];
    snprintf(sun, sizeof(sun),
             "sun shadows %s (key %d), local shadows %s (key %d, unshadowed %s, clearance %.0f/%.0f cm), faces cast "
             "%s (key %d), biases normal %.2f cm + %.4f/cm, light %.2f cm, hair %.2f cm; AO %s (key %d), %u rays a "
             "pixel to %.0f cm, biases normal %.2f cm + %.4f/cm, strength %.2f, power %.2f",
             profile.Uses(lighting::kSun) ? "on" : "off", g_sun_key, profile.Uses(lighting::kLocal) ? "on" : "off",
             g_local_key, g_local_unshadowed ? "on" : "off", g_local_clearance, g_local_unshadowed_clearance,
             g_face_shadows ? "yes" : "as the game", g_face_shadows_key, g_normal_bias, g_normal_scale, g_light_bias,
             g_hair_bias.load(), profile.Uses(lighting::kAo) ? "on" : "off", g_ao_key, AoRayCount(),
             g_ao_radius.load(std::memory_order_relaxed), g_ao_normal_bias, g_ao_normal_scale,
             g_ao_strength.load(std::memory_order_relaxed), g_ao_power);
    const std::string ambient = LightingDescription(profile) + ", " +
                                std::to_string(ff7rt::probes::UpdatedCount(g_probe_settings)) + " probes per update, " +
                                std::to_string(g_probe_settings.rays) + " rays each";
    g_part.Log(reshade::log::level::info,
               std::string("Loaded, built from commit " FF7RT_COMMIT "; ") + sun + "; " + ambient + "; capture " +
                   (capture_enabled ? "on" : "off") + ", survey every " + std::to_string(capture.survey_every) +
                   " frames, rebuilds at most every " + std::to_string(capture.rebuild_frames) + " frames (" +
                   std::to_string(capture.max_rebuilding) + " at a time, a cut only coarser after " +
                   std::to_string(capture.coarsen_frames) + " frames), BLAS builds at most " +
                   std::to_string(capture.blas_builds_per_frame) + " (" + std::to_string(capture.blas_builds_on_cut) +
                   " for new shapes on a camera cut) and " + std::to_string(capture.blas_triangles_per_frame) +
                   " triangles a frame; using " + g_reflection.path().string() + ".");
  } else {
    capture_enabled = false;  // without reflection no pass is recognized
    g_part.Log(reshade::log::level::error, "No shader reflection, so no capture: " + reflection_error);
  }
}

}  // namespace ff7rt::addon
