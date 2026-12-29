// The FF7 Rebirth Ray Tracing add-on's state and what its source files share (addon.cpp: the registration, the
// settings, the device, the present and the log; addon_pipelines.cpp: which of the game's pipelines are which;
// addon_lists.cpp: each command list's bindings, and putting the game's compute state back; addon_passes_*.cpp: our
// work at the game's environment passes, character and prop draws, light draws, GI/composite, and water). Not for other
// files.
// SPDX-License-Identifier: MIT

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <reshade.hpp>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "capture_manager.hpp"
#include "common/dxc.hpp"
#include "common/layouts.hpp"
#include "common/part.hpp"
#include "common/recent.hpp"
#include "composite_patch.hpp"
#include "direct_light.hpp"
#include "draw_pipelines.hpp"
#include "dxil_names.hpp"
#include "frame_capture.hpp"
#include "game_passes.hpp"
#include "gi.hpp"
#include "hair_light.hpp"
#include "lamp_scan.hpp"
#include "lamps.hpp"
#include "lighting_profile.hpp"
#include "mist.hpp"
#include "probes.hpp"
#include "reflections.hpp"
#include "screen_pass.hpp"
#include "sun_map.hpp"
#include "sun_scale.hpp"
#include "view_layout.h"
#include "water.hpp"
#include "water_indirect.hpp"
#include "water_patch.hpp"

namespace ff7rt::addon {

using namespace reshade::api;

namespace fs = std::filesystem;

inline ff7r::Dxc g_reflection;

// The add-on's log lines and settings: FF7RebirthRayTracing.ini, its own section and log prefix
// (tools/session_summary.py reads the prefix).
inline ff7r::Part g_part("RayTracing", "FF7RebirthRayTracing", "FF7 Rebirth Ray Tracing: ");

inline UINT g_srv_increment = 0;

inline ff7rt::mesh_views::Registry g_mesh_registry;
inline bool g_inspect_views = false;
inline bool g_trace_transfers = false;
inline ff7rt::capture::Manager g_manager;

inline std::atomic<bool> g_manager_ready{false};

// Our passes into the game's textures at its light draws (screen_pass.hpp): ready once made at the device.
inline ff7rt::screen::Pass g_screen_pass;

inline std::mutex g_screen_mutex;  // the pass's pipelines and render target views

inline std::atomic<bool> g_screen_ready{false};

// UI edits are queued until a present. Only the present thread publishes choices to the renderer.
static_assert(std::atomic<lighting::Profile>::is_always_lock_free);
inline std::atomic<lighting::Profile> g_requested{}, g_active{};
inline lighting::Profile Profile() {
  return g_active.load(std::memory_order_relaxed);
}

// Local-light shadows: Tier 1 replaces shadow-mapped local lights via LightAttenuationTexture (LocalShadows=1,
// LocalShadowsKey); Tier 2 optionally shadows large nearby unshadowed room lamps via scratch RT + additive composite
// (LocalShadowsUnshadowed=0 by default).
inline int g_local_key = 0;
// Build 43 (session 77): the faces cast our shadows (FaceShadows in the ini, 0 at the start; FaceShadowsKey, tests:
// 225, an OEM key of no US keyboard, in the test sessions' ini). The game leaves the eyes, teeth, lashes and brows
// out of its shadow maps (the skin of the face casts); ours can trace them: capture::Manager::SetNonCasterSkinnedCast.
inline std::atomic<bool> g_face_shadows{false};
inline int g_face_shadows_key = 0;
inline std::atomic<bool> g_local_unshadowed{true};
inline std::atomic<int> g_local_soft_override{-1};  // -1: follow RrForm(kRrSun); 0: point ray; 1: area-light soft disc
inline float g_local_clearance = 0.0f;              // cm stopped short of shadowed light source (Tier 1)
inline float g_local_unshadowed_clearance = 25.0f;  // cm stopped short of unshadowed light source (Tier 2)
// The pre-exposed light worth its rays in every frame, both tiers (local_shadow.hlsl, GoesOut); about 1 is the
// picture's white. 0: every pixel in a lamp's reach.
inline float g_local_sure_light = 0.05f;
inline float g_local_unshadowed_min_radius =
    250.0f;  // cm minimum radius to shadow in Tier 2 (skips small sconces/bulbs)
inline float g_local_unshadowed_max_dist = 10000.0f;  // cm maximum distance from camera to CullSphere edge in Tier 2
// Tier 2's lamps a frame, the nearest (lamps::NearestPick): at most this many and their boxes this many screens.
inline uint32_t g_local_unshadowed_max_count = 32;
inline float g_local_unshadowed_max_screens = 8.0f;
inline std::mutex g_local_pick_mutex;
inline ff7rt::lamps::NearestPick g_local_pick;

// These are development-only switches for the offline/diagnostic runs.
inline bool g_diagnostics = false;
// Capture-only controls. The low six bits go to capture_tests.hlsli. 64 uses
// the earlier RT character integrator, 128 keeps native direct lighting,
// 256 isolates sun bounce. 512 through 4096 select reference paths for profiling.
// 8192 through 32768 compare visible water reflection hits. See docs/settings.md.
inline std::atomic<uint32_t> g_capture_test{0};
inline const char* LightingName() {
  return Profile().Path() ? "Path tracing" : "Ray tracing";
}
inline int g_toggle_key = VK_F2;

// The keys that switch individual passes (virtual-key codes, from the ini).
inline int g_sun_key = 0, g_ao_key = 0, g_gi_key = 0;

// ShowState: the compact top-left status label (addon_overlay.cpp). ShowDebugState: full per-pass debug rows.
inline std::atomic<bool> g_show_state{false};
inline std::atomic<bool> g_show_debug_state{false};
// GlossyMotionLog: a log line a frame of the glossy parts' own motion and form (reflections::DescribeMotion; build 59,
// for the thresholds' sessions).
inline bool g_glossy_motion_log = false;

// ReShade's overlay event, every frame: the top-left label (addon_overlay.cpp), and settings in ReShade's Add-ons tab.
void OnReshadeOverlay(effect_runtime* runtime);
void DrawSettings(effect_runtime* runtime);
void SceneOnForOurs();
// Our reflections and direct light made ahead of the first SampleGI, at ours' start (addon_passes_gi.cpp).
void MakeAheadOfSampleGi(ID3D12Device* d3d, std::string& text);

inline float g_normal_bias = 2.0f, g_normal_scale = 0.002f, g_light_bias = 1.0f;
// Where a hair pixel's shadow ray starts (hair_light.hpp; the toggle hair_start, in 1/100 cm).
inline std::atomic<float> g_hair_bias{ff7rt::kHairStart};
// Who takes more rays than one to a lamp, and in the ambient occlusion (surface_rays.hlsli, BodyRaysLog2): eyes, hair
// and brows, and with path tracing the skin too (its light passes' are SubsurfaceLampRaysShift's); or as a test's
// toggle hair_pairs says (0-2).
inline std::atomic<int> g_hair_pairs{-1};
inline uint32_t PairsOr(uint32_t usual) {
  const int set = g_hair_pairs.load(std::memory_order_relaxed);
  return set >= 0 ? static_cast<uint32_t>(set) : usual;
}
inline std::atomic<float> g_hair_lets{ff7rt::kHairLets};  // the share of a light one card of hair lets past

// Stage 3: our ray-traced AO (RtAo in the ini: on at the start), switched by RtAoKey; its rays a pixel, radius, biases
// and map (screen_pass.hpp, Inputs).
inline uint32_t g_ao_rays = 2;

// Limit the default to contact occlusion. The 5 m test radius also shaded whole rooms in Kalm.
// These are independent, live controls. Render workers and the settings overlay run on different threads.
using ff7rt::screen::kDefaultAoRadius;
inline constexpr float kDefaultAoStrength = 0.80f;
inline std::atomic<float> g_ao_radius{kDefaultAoRadius}, g_ao_strength{kDefaultAoStrength};
// BouncedLight: what the bounced light is multiplied by where it is shown.
inline constexpr float kLeastBounced = 0.5f, kMostBounced = 4.0f;
inline std::atomic<float> g_bounced_light{1.0f};
// Tests of the day's light (day_light.hlsli). day: 2 it alone, 3 all but it (else -1). eye: how many times it is shown,
// in percent (100: as it is; -1 by how far the eye has adjusted).
// eye_lamps: how much of the lamps' bounced light is shown so too, in percent (-1: the build's own).
inline std::atomic<int> g_day{-1}, g_eye{-1}, g_eye_lamps{-1};
// Tests of the light the lamps are given beside their own (lamp_lift.hpp): how many times its own strength a lamp has
// with it at the most, in percent (100: none), and how many cd. fire_times: how many times a lamp's a fire has, in
// percent. -1: the build's own.
// lamp_nit: how many cd for each nit of the picture's white, in percent. lamp_gleam: how much of a lamp's added light
// shows in what shines, in percent. found_times: how many times what it shows a lamp gives that the game has no light
// for (found_lamps.hpp), in percent (0: none is given). found_copies: whether the copies of such a lamp are lamps too.
inline std::atomic<int> g_lamp_times{-1}, g_lamp_most{-1}, g_fire_times{-1}, g_candle_share{-1}, g_lamp_nit{-1},
    g_lamp_gleam{-1}, g_found_times{-1};
inline std::atomic<bool> g_found_copies{true};
// The game's mist in what our mirrors show (mist.hlsli; tests, CaptureSequence toggle mist=0: without it).
inline std::atomic<bool> g_mist{true};
inline float g_ao_normal_bias = ff7rt::screen::kDefaultAoBias, g_ao_normal_scale = ff7rt::screen::kDefaultAoScale,
             g_ao_power = 1.0f;

// GI and reflections share the probes. Either can need them independently at any time.
inline std::atomic<bool> g_gi_ready{false};

// Stage 5: the composite's pipelines (patched into a clone, or refused: the last reason) and SampleGI's pipelines.
inline std::atomic<uint32_t> g_known_composites{0}, g_composite_clones{0}, g_composite_refused{0}, g_known_sample_gi{0};

// DDGI probe cascades (probes.hpp): far-field bounce cache for PathIndirect/HybridRr, and direct ambient source on
// Low quality or RrForm=0. ProbesAoSpacing scales AO radius while probes light the picture directly.
inline ff7rt::probes::Settings g_probe_settings;

inline std::atomic<bool> g_probes_ready{false};

inline float g_probes_ao_spacing = 1.0f;

// Whether our scene fits the view (scene_fit.hpp; docs/plan.md, "Build 2 of the probes"): its pass is made. Our sun,
// AO and ambient passes need its verdict (without it they do not run).
inline std::atomic<bool> g_fit_ready{false};

// The sky that our rays have found since the light first ran (sky.hpp; the log's).
inline std::atomic<bool> g_sky_known{false};
inline std::atomic<float> g_sky_nits[3];
inline std::atomic<int> g_sky_by{0};          // ff7rt::Sky::By
inline std::atomic<float> g_sky_shown[2];     // what the picture has shown of it here (ff7rt::Sky::Seen)
inline std::atomic<bool> g_sky_clouds{true};  // that counts under a sun too (sky_clouds, a film's switch)

// Ambient & Path Tracing quality preset (AmbientQuality; AmbientQualityKey cycles it when ShowDebugState=1):
//   low:    DDGI probes only (composite kProbes with AO)
//   medium: 1-ray indirect, lower glossy cutoff
//   high:   default Path Tracing quality (2 char rays)
//   ultra:  2-hit indirect / 4 char rays
enum AmbientQuality : uint32_t { kQualityLow = 0, kQualityMedium, kQualityHigh, kQualityUltra, kQualities };
inline int g_quality_key = 0;
inline std::atomic<uint32_t> g_ambient_quality{kQualities};  // override for tests
inline uint32_t ActiveQuality() {
  const uint32_t override_quality = g_ambient_quality.load(std::memory_order_relaxed);
  if (override_quality < kQualities) return override_quality;
  const auto p = Profile();
  return p.Path() && !p.Quality(lighting::kPathTracing) ? kQualityMedium : kQualityHigh;
}

inline const char* QualityName(uint32_t quality) {
  return quality == kQualityLow      ? "low"
         : quality == kQualityMedium ? "medium"
         : quality == kQualityHigh   ? "high"
                                     : "ultra";
}

// Which ambient lighting engine writes EnvironmentIrradianceB at SampleGI (and determines which composite clone binds):
//   kOff:          disabled or not yet ready (game's original composite & SampleGI)
//   kPathIndirect: Stage 7 Software-SER 3-pass indirect (writes B + reflections buffer; composite uses kOurs)
//   kHybridRr:     Stage 6 RR-form per-pixel indirect (RecordPixelLight -> B; composite uses kOurs)
//   kProbesOnly:   DDGI probe cascades alone (Low quality or RrForm=0; composite uses kProbes with AO)
enum class AmbientEngine : uint8_t { kOff = 0, kPathIndirect, kHybridRr, kProbesOnly, kReflectionsOnly, kWaterOnly };

inline const char* AmbientEngineName(AmbientEngine engine) {
  switch (engine) {
    case AmbientEngine::kPathIndirect:
      return "PathIndirect (Software-SER 3-pass)";
    case AmbientEngine::kHybridRr:
      return "RR per-pixel indirect";
    case AmbientEngine::kProbesOnly:
      return "DDGI probes";
    case AmbientEngine::kWaterOnly:
      return "water lighting only";
    case AmbientEngine::kReflectionsOnly:
      return "reflection lighting only";
    default:
      return "off";
  }
}

// The reflection rays use the cascades past their hits even if diffuse GI is left to the game.
inline int g_reflections_key = 0;
inline std::atomic<bool> g_reflections_ready{false}, g_reflections_failed{false};
inline uint32_t g_reflections_size[2] = {};  // the view rect they were made for
// The game's SSR pipelines known, their draws, those of them whose shader reads no motion vectors (ours then have
// none), our reflections' rays at SampleGI and their resolves at the composite, those skipped (the last reason), the
// composite clones made with the specular path and those it was refused for (the last reason).
inline std::atomic<uint32_t> g_known_ssr{0}, g_specular_clones{0}, g_specular_refused{0};
inline std::atomic<uint64_t> g_joint_passes{0};
inline std::atomic<uint64_t> g_ssr_draws{0}, g_ssr_unmoved{0}, g_reflection_rays{0}, g_reflection_resolves{0},
    g_reflections_skipped{0};
inline std::mutex g_reflections_mutex;
inline std::string g_reflections_skip_why, g_specular_why;

// "Every effect as NVIDIA intends" (docs/plan.md, stage 6; NVIDIA's Ray Reconstruction guide, docs/recon.md): the RR
// form of the effects RrFormEffects names (a mask: 1 the sun shadows, 2 the AO, 4 the ambient light, 8 the
// reflections), each pixel's own independent samples a frame with no history or filter of ours in front of Ray
// Reconstruction; on at the start with RrForm=1, switched by RrFormKey (0: none; F18 in the test sessions' ini).
enum RrEffect : uint32_t { kRrSun = 1, kRrAo = 2, kRrAmbient = 4, kRrReflections = 8, kRrAll = 15 };
inline uint32_t g_rr_effects = kRrAll;
inline std::atomic<bool> g_rr_form{true};
inline int g_rr_form_key = 0;
// The RR form's traced hits for the ambient light's and the reflections' rays (RrFormHits: 1 or 2; the cascades past
// them): two the nearer the reference, one about half the cost. RrRoughOneHit=1 (default): when RrFormHits=2, rough
// reflections (roughness >= 0.4) trace 1 hit + stochastic cascades (halves rough noise, -0.8 ms Kalm / -0.3 ms hall).
// RrAoRays=1 (default): AO rays per pixel in RR-form (DLSS-RR denoises 1-spp white noise; halves AO GPU cost).
inline std::atomic<uint32_t> g_rr_hits{1};
// The bounce cache as the build before session 112's had it, a bit each (probes.hpp's SetBounceTest: 1 a miss the
// cascades' light, 2 unasked cells freed after 64 frames, 4-16 the update's hop in parts, 1024 no cells for what moves;
// tests, CaptureSequence toggle bounce_test).
inline std::atomic<uint32_t> g_bounce_test{0};
// More of its bits, the add-on's own: the caches keep the last shot's light over a camera cut, as they did until
// 2026-12-25; no update of the probes at once in a cut's first frame; and none of their own then for the probes that
// the people in the picture ask (probes::RecordUpdateAsked).
inline constexpr uint32_t kKeepLastShot = 128, kNoUpdateAtOnce = 256, kNoUpdateAsked = 512, kBounceTestBits = 4095;
// The environment's rays a pixel in the path-traced mode (probes::SetPathRays: 0 by the quality; tests,
// CaptureSequence toggle path_rays=0..8).
inline std::atomic<uint32_t> g_path_rays{0};
// Two pixels of scenery with one ray in ray tracing's Performance (probes::SetSceneryPairs; the INI's
// SceneryPairs, CaptureSequence toggle pairs).
inline std::atomic<uint32_t> g_scenery_pairs{1};
// The bounce cache (BounceCache; bounce_cache.hlsli, docs/plan.md "The indoor cost"): the RR form's rays end at an
// environment hit where it holds light, that light for the rest; its update each frame after the probes' blend.
inline std::atomic<bool> g_bounce_cache{true};
// RrCharacterHits: the characters' and detail pixels' own pass's traced hits (RecordPixelLight's extra_hits), apart
// from RrFormHits: with the bounce cache their second hit costs nearly nothing (8760: 2.20 ms against 2.27 with one)
// and spares them the cascades where a ray meets a character or a cell not filled yet (session 69's blotches).
inline std::atomic<uint32_t> g_rr_character_hits{2};
// BounceCacheKey (tests: 226, VK_OEM_102, on no US keyboard, in the test sessions' ini): build 53's form (the cache,
// one hit) against build 52's (no cache, two hits), for an orbit or capture A/B by one key.
inline int g_bounce_cache_key = 0;
// PropsAsEnvironment (build 54, docs/plan.md "The characters' pass"): the characters alone (skinned draws) take the
// characters' and detail pixels' own pass, a prop's pixels the environment's rays (RR keeps the history of what stands
// still); PropsKey (tests: 227, an OEM key on no US keyboard) switches it.
inline std::atomic<bool> g_props_as_environment{true};
// Tests (session 112, "A place first seen"): every environment material the neutral grey, as if none were captured
// (toggle albedo_off): nothing our light reads changes when a place's materials land.
inline std::atomic<bool> g_albedo_off{false};
inline int g_props_key = 0;
// The characters' glossy and metal parts' reflections (reflections.hpp, Settings: glossy_form; docs/plan.md "Ray
// Reconstruction offline", session 89): RrGlossyForm 0 by their own motion (build 57: all the way while still, build
// 55's form as they move; build 58: their motion held a moment after they stop; build 59: from 1.5 render pixels a
// frame, not their sway as Cloud stands), 1 build 55's (each ray to
// RrCharacterReach and the cascades' light past it, whose cosine-wide average made Cloud's sword matte), 2 build 56's
// (all the way: crumpled foil as Cloud runs), 3 the debug view (white where they take build 55's form). GlossyFormKey
// (tests: 230, an OEM key on no US keyboard) cycles 0, 2, 3.
inline std::atomic<int> g_rr_glossy_form{0};
inline int g_glossy_form_key = 0;
inline const char* GlossyFormName(int form) {
  return form == 1   ? "to their reach (build 55)"
         : form == 2 ? "traced all the way (build 56)"
         : form == 3 ? "their own motion shown white"
                     : "by their own motion, held (build 59)";
}
// The game's passes ours replace (docs/plan.md, "The game's passes ours replace" and "..., as the default"): its AO
// chain (the main draw, the blurs, the resolve), its SSR draw and the sun's shadow projections, on with SkipGamePasses
// in the ini (1 at the start). The capture toggles skip_ssr, skip_ao and skip_sunproj switch them one by one. Where one
// is on, ours are on and ran lately (OursRanLately; 300,000 frames of logs hold none in which the game's ran and ours
// did not), the add-on records the game's draw under our scene's fit predicate (scene_fit::BeginPredicate), so that it
// runs only where our scene does not fit the view, and what stands in for it under the other: SSR's texture cleared to
// no reflection (ours written over it at the composite), the AO texture cleared to unoccluded (ours over it at the
// first reader); the sun's attenuation starts the frame at 1 and ours write it. skip_shadows (a test only: 1 every map,
// 2 the sun's atlas, 3 the lamps') skips the shadow maps' depth drawing outright (our scene still records each draw
// first). The counts: the game's draws recorded under the predicate, the shadow draws and dispatches skipped.
inline std::atomic<bool> g_skip_ssr{true}, g_skip_ao{true}, g_skip_sun_projection{true};
inline std::atomic<uint32_t> g_skip_shadows{0};
inline std::atomic<uint64_t> g_skipped_ssr{0}, g_skipped_ao_draws{0}, g_skipped_ao_resolves{0},
    g_skipped_sun_projections{0}, g_skipped_shadow_draws{0}, g_skipped_shadow_dispatches{0};
// The presents so far (from 1; those that show a new frame of the game's, frame_clock.hpp) and the present at which
// each of ours last ran (0: never). Ours ran lately when that was this present or one of the last kPresentsLately
// (lighting_profile.hpp): a pass of ours that stops running gives the game's back after so many (switched off by its
// key, at once: each skip asks the key).
inline std::atomic<uint64_t> g_presents{1}, g_sun_ran_at{0}, g_ao_ran_at{0}, g_reflections_ran_at{0},
    g_direct_ran_at{0}, g_gi_ran_at{0}, g_local_ran_at{0};
// Stage 7 item 3 (docs/plan.md, "PathTraced"): the game's lit light draws (local lights + sun) skipped where our scene
// fits and replaced by our direct_light pass (lamps + soft-disc sun -> OutTextureColor UAV at AtComposite).
inline std::atomic<bool> g_path_indirect{true};  // Stage 7 item 4: unified 1-path indirect while PathTraced=1
inline int g_path_traced_key = 0;
inline std::atomic<bool> g_direct_ready{false}, g_direct_failed{false};
inline std::atomic<lighting::DirectView> g_direct_view{};
inline uint32_t g_direct_size[2] = {};
inline std::atomic<uint64_t> g_direct_passes{0}, g_direct_skipped{0}, g_skipped_local_lights{0},
    g_skipped_local_projections{0}, g_skipped_sun_lights{0};
// Path tracing's views judged before the first light it takes from the game, and those judged only after (the reason in
// g_direct_judge_why, under g_direct_mutex).
inline std::atomic<uint64_t> g_direct_judged_first{0}, g_direct_judged_late{0};
inline std::atomic<uint64_t> g_marks{0}, g_marks_coloured{0};  // views marked, and those with their base colour
inline std::mutex g_direct_mutex;
inline std::string g_direct_skip_why, g_direct_judge_why;
// Our lighting is noise without Ray Reconstruction (docs/plan.md, stage 8, item 1): off until NPC Motion's runs and
// while it does not (FollowRayReconstruction, addon.cpp), the player's chosen lighting mode left as it is.
// RequireRayReconstruction=0 in the ini (development: a capture tool where it cannot run) runs ours regardless.
inline std::atomic<bool> g_rr_missing{true};
// Ours started (StartOurs, addon.cpp: the capture, the passes' resources) and taken up at a present: at the device's
// start with RequireRayReconstruction=0, else from Ray Reconstruction's first evaluation on (a player without it
// pays nothing: the capture's 2.3 GB and a millisecond a frame, docs/plan.md, stage 8, item 1). Until then nothing
// of ours runs in the game's command lists (CommandListData::live, read at each list's reset).
inline std::atomic<bool> g_ours_live{false};
// Off for the session, decided at the load where Ray Reconstruction cannot run (SessionOffWhy, addon.cpp): no event of
// the game's registered, so not even ReShade's calls into our callbacks cost a frame anything.
inline bool g_session_off = false;
// For the game's per-list callbacks, before ReShade's lookup of the list's data: nothing to do before ours start.
inline bool OursLive() {
  return g_ours_live.load(std::memory_order_relaxed);
}
// What the player has on asks for light of ours, whether it runs yet or not (for the frames to come: what the key and
// the overlay chose last).
inline bool LightingWanted() {
  const auto p = g_requested.load();
  return !g_session_off && p.enabled && (p.Path() || p.AnyEffect());
}
inline bool g_require_rr = true;
inline std::mutex g_rr_missing_mutex;
inline std::string g_rr_missing_why;  // for the overlay: why it does not run (empty: not known yet)
inline bool LightingOn() {
  return Profile().enabled && !g_rr_missing.load(std::memory_order_relaxed) &&
         g_ours_live.load(std::memory_order_acquire);
}
inline std::string RrMissingWhy() {
  std::lock_guard lock(g_rr_missing_mutex);
  return g_rr_missing_why;
}
inline bool SunOn() {
  return LightingOn() && Profile().Uses(lighting::kSun);
}
inline bool LocalOn() {
  return LightingOn() && Profile().Uses(lighting::kLocal);
}
inline bool GiOn() {
  return LightingOn() && Profile().Uses(lighting::kGi);
}
inline bool ReflectionsOn() {
  return LightingOn() && Profile().Uses(lighting::kReflections);
}
inline bool OursRanLately(const std::atomic<uint64_t>& ran_at) {
  const uint64_t ran = ran_at.load(std::memory_order_relaxed);
  return ran != 0 && g_presents.load(std::memory_order_relaxed) - ran <= lighting::kPresentsLately;
}
// The light round each pixel and its reflections are both ours: their rays find what stands close by themselves, and
// the composite takes no AO where they wrote. All that still reads it are the game's lamps and sun, for the creases
// in what they light, and the game's own AO serves them as it does in path tracing: ours took 1 to 6 ms a frame there
// for the same picture (docs/recon.md, "Ambient occlusion beside our bounced light").
inline bool AmbientTraced() {
  return !g_diagnostics && GiOn() && ReflectionsOn() && OursRanLately(g_gi_ran_at) &&
         OursRanLately(g_reflections_ran_at);
}
inline bool AoOn() {
  return LightingOn() && Profile().Uses(lighting::kAo) && !AmbientTraced();
}
// Latch demand at present, after the translucent draw. Keep the game's opaque
// composite, lamp selection and shadows when only water needs probe lighting.
inline std::atomic<uint64_t> g_water_seen{0}, g_water_ran_at{0};
inline std::atomic<bool> g_water_active{false};
inline bool WaterOnlyActive() {
  return g_water_active.load(std::memory_order_relaxed) && LightingOn() && Profile().WaterOnly();
}
inline bool OpaqueLightingOn() {
  return GiOn() || ReflectionsOn();
}
inline bool NeedsProbes() {
  return OpaqueLightingOn() || WaterOnlyActive();
}
// The bounced light is ours, as the player has it. The lamps that the game shadows by nothing then cast shadows too,
// for what they light would stand out from it. (The developer's paths, g_diagnostics, have settings of their own for
// this.)
inline bool BouncedOn() {
  return !g_diagnostics && OpaqueLightingOn();
}

// What our direct light needs, in either mode.
inline bool DirectPossible() {
  return GiOn() && g_gi_ready.load(std::memory_order_relaxed) && g_probes_ready.load(std::memory_order_relaxed) &&
         g_composite_clones.load(std::memory_order_relaxed) > 0 && g_manager_ready.load(std::memory_order_relaxed) &&
         g_fit_ready.load(std::memory_order_relaxed) && !g_direct_failed.load(std::memory_order_relaxed);
}
inline bool PathTracedActive() {
  return Profile().Path() && DirectPossible() && !g_reflections_failed.load(std::memory_order_relaxed) &&
         g_specular_clones.load(std::memory_order_relaxed) > 0;
}
// Ray tracing's lamps and sun by that one pass too, in place of the game's draw and a shadow of ours for each: with its
// global illumination and its shadows alone (without either the game's lights stay).
enum DirectLights : uint32_t { kDirectLamps = 1, kDirectSun = 2 };
inline uint32_t DirectLightsWanted() {
  if (PathTracedActive()) return kDirectLamps | kDirectSun;
  if (g_diagnostics || Profile().Path() || !DirectPossible()) return 0;
  return (LocalOn() ? kDirectLamps : 0u) | (SunOn() ? kDirectSun : 0u);
}
inline std::atomic<bool> g_rr_rough_one_hit{true};
inline std::atomic<uint32_t> g_rr_ao_rays{0};  // test override, zero follows the profile
inline std::atomic<bool> g_emissive_reflections{true};
inline std::atomic<uint32_t> g_emissive_k{0};  // 0: default roughness-aware cap (16); 255: unclamped
inline std::atomic<uint64_t> g_emissive_passes{0};
// The RR form's ambient light on the characters and props (docs/plan.md, stage 6, "The characters' far field"): Ray
// Reconstruction keeps little history there, so a rare bright ray (the sky through an opening) showed as a dot
// (session 54). RrCharacterReach (0-7; 3, 1 m, the default): their first ray traced that far (25 cm x 2^(code - 1)),
// the far field past it from the cascades (offline their noise 0.19x, their flares' light 78% -> 1.5%, no cost; their
// light 0.98x the reference against 1.05x, hair 0.83x against 1.08x); 0 their rays all the way. RrCharacterRays (1-15,
// default 3 since build 41, 4 before): their rays a frame (with the far field their rays stop at 1 m; with
// RrCharacterFarLookups they bring only what they meet within it, the open directions' far field coming from those).
// RrCharacterKey switches both off and on (0: none; F21 in the test sessions' ini).
inline uint32_t g_rr_character_rays = 3;
inline uint32_t g_rr_character_reach = 3;
inline std::atomic<bool> g_rr_character_on{true};
inline int g_rr_character_key = 0;
// Contact shading (RrFormContact, a mask; session 81's end: Cloud's feet and the chairs ungrounded): 1 (build 48) the
// RR form's environment pixels' first hop meets the characters and props too, not the environment alone, so what stands
// on a floor occludes its light there (RecordPixelLight's details bit 26); 2 (build 49) the
// characters' own pixels' first hop within their reach likewise (bit 27: an arm by the body, a seated person). 3, both,
// the default.
inline std::atomic<uint32_t> g_rr_contact{3};
// Optional extra rays on static foreground/normal-jump detail pixels (RrFormDetail=0, the default since build 37d /
// session 71: Builds 32-33 fixed the edge/rivet/palm leaks at the root, and keeping static pixels on one uniform 1-ray
// reach=0 integrator eliminates all pole/rivet/character outlines while saving ~0.5 ms GPU time at 4K). RrDetailKey
// switches it (0: none; F23 in the test sessions' ini).
inline std::atomic<bool> g_rr_detail{false};
inline int g_rr_detail_key = 0;
// RrDetailNormal: a neighbour's normal at a smaller cosine than this marks a detail pixel (default 0.95, ~18 degrees:
// the rounded bevels too, whose normal turns over several pixels; session 59's wall corner. Build 28 had 0.8, ~37
// degrees). RrDetailViewKey (tests, F24): the ambient light shows the detail pixels white and the characters' half as
// bright, instead of the light.
inline float g_rr_detail_normal = 0.95f;
// RrDetailRays (0-15, default 2; 0: same as RrCharacterRays): rays per static detail pixel (leaves, rivets, edges)
// while moving characters still take full RrCharacterRays (4). Cuts Kalm PixelLight by ~1.2 ms with 1 m far-field kept.
inline std::atomic<uint32_t> g_rr_detail_rays{2};
inline std::atomic<bool> g_rr_detail_view{false};
inline int g_rr_detail_view_key = 0;
// PixelLight term-isolation diagnostics (tests, CaptureSequence toggle rr_diag=0..63): bit 0 no sun, 1 no lamps (these
// two also in path tracing's direct light), 2 no sky, 3 no cascades, 4 the game's own light through Mode::kOurs, 5 zero
// light through Mode::kOurs.
inline std::atomic<uint32_t> g_rr_diag{0};
// Which of the RR form's two passes g_rr_diag acts in (tests, CaptureSequence toggle diag_pass): 0 both, 1 the
// environment's alone (PixelLight), 2 the characters' alone (PixelLightExtra); the hair sparkles of 2026-12-06.
inline std::atomic<uint32_t> g_rr_diag_pass{0};
// Path tracing's test switches (tests, CaptureSequence toggle pt_debug=0..268435455; 0 in play), each a sum of:
//   1, 8  stop character rays at the static probes' reach even for moving surfaces, on even or odd squares
//         respectively (both bits: everywhere). PathIndirectChar, the cabin test in docs/recon.md.
//   2     no traced light on characters' diffuse (path_indirect.hlsl, which sees the low 16 bits)
//   4     a glossy ray's hit is a diffuse surface alone, as the hits of the tests' reference are: no reflection off a
//         metal on from it, none of a metal's colour in what it gives back (probes_common.hlsli, GatherRayDirectSpec)
//   16    eight diffuse rays on characters (path_indirect.hlsl)
//   32    the cascades' light at a glossy ray's first hit, as before 2026-12-29 (GatherRayDirectSpec, HitBounce)
//   64    no bounced light at a glossy ray's first hit (GatherRayDirectSpec; with 0 and the tests' reference, the
//         measure of the cascades' light there: probes_test --pt-reference)
//   128   the game's velocity shown as our direct light: black where a pixel does not move on its own, a grey that
//         grows with the pixels it moves a frame (direct_light.hlsl, which sees bits 0-7)
//   256   characters' diffuse rays stratified a pixel on its own, not as one net over the pixels (path_indirect.hlsl);
//         and skin's rays in the light passes as every other pixel's, in either mode (surface_rays.hlsli, PassRaysOf)
//   512   subsurface pixels with the rays of every character pixel (probes.cpp, SubsurfaceRaysShift; the light passes'
//         too)
//   1024  subsurface pixels with no more rays after a camera cut (the same)
//   2048  the glossy samples as before stage 7 item 5: a frame's rays summed over their own weights' sum, a rough
//         dielectric's reflection the cosine ray's light unweighted (path_indirect.hlsl)
//   4096, 8192  the characters' glossy hold shown on one colour of squares only, or on the other (reflections.hlsl,
//         ReflectHold, Settings::held_test): both forms in every frame of a film, for tools/film.py --squares
//   16384 the hold's mean does not step with the light's level (the same)
//   262144 the hold's share of a frame fixed as before session 112, not raised where the light trends
//         (reflections.hlsl, HeldShare; Settings::held_test's bit 3)
//   2097152, 4194304  glossy hits lit by the static scene alone on even or odd squares, both everywhere
//   8388608  omit moving hits from character diffuse rays on even squares (cut 20 flash test)
//   16777216  each of the characters' diffuse rays takes the light at its own end, as before 2026-12-24, and what their
//         rough parts and hair mirror is the mean of that (far_light.hlsli)
//   Pictures in place of the scenery's light, with no other light in them, by number x 16777216 (path_indirect.hlsl,
//   Picture): 33554432 where its diffuse rays end; 50331648 whether the bounce cache's ray to the sun gets there and
//         what stops it; 67108864 the light of the rays that end far off alone; 134217728 the light the bounce cache
//         has at each pixel's own surface; 150994944 the surface as a ray of our light sees it; 167772160 a light of
//         300 nits; 201326592 none
inline std::atomic<uint32_t> g_pt_debug{0};
// What stops the light of each pixel's strongest lamp, shown as path tracing's direct light (tests, CaptureSequence
// toggle blockers): 1 what it is and how far along the way, 2 whether the lamp's own middle sees the point of its
// disc (direct_light.hlsl, bits 64 and 32); 3 the pixels lit as a body's.
inline std::atomic<uint32_t> g_show_blockers{0};
// A camera cut on demand (tests, CaptureSequence toggle cut=N: at the N-th present after the step began, so with
// N = the step's settle + 4 the step's fifth frame is the first after the cut): that frame's lamps start without
// their history (direct_light.hlsl's kFlagCut) and Ray Reconstruction starts its history anew (NPC Motion's
// FF7NM_TestCut), as after a cut of the game's between two views of one room.
inline std::atomic<bool> g_test_cut{false};
inline std::atomic<bool> g_test_cut_ambient{false};  // the same for the ambient light's passes (FramesSinceCut)
// Ray Reconstruction's history anew at every present (tests, CaptureSequence toggle rr_fresh=1; NPC Motion's
// FF7NM_TestCut): each frame denoised from itself alone, so a film shows our light frame by frame without RR's settle
// (docs/plan.md, "Light that comes back with the view"). Nothing else of a cut: our lamps' and ambient light's
// histories go on, and NPC Motion's report of the game's cuts (FF7NM_InCameraCut) is the game's alone.
inline std::atomic<bool> g_rr_fresh{false};
// The frames since the last camera cut, 0 in a cut's first frame, 255 and more as 255 (addon_passes_gi.cpp's
// FramesSinceCut, once a view frame at our first light pass or SampleGI's dispatch). Ray Reconstruction has no history
// of the picture in that frame, so what only history cleans takes more rays then (probes.cpp, SubsurfaceRaysShift).
// g_cut_frame: the view frame last counted. A cut's first frames by what told of them: the View's View_CameraCut, the
// camera's jump from the frame before, and, a frame late, the game's reset of its DLSS (NPC Motion's
// FF7NM_InCameraCut). g_new_shot: that frame is the first one known to be of another shot (a cut's first, or its second
// where the first went unseen): what a pass kept of the last shot goes then, once.
inline std::atomic<uint32_t> g_since_cut{255};
inline std::atomic<bool> g_new_shot{false};
inline std::atomic<uint32_t> g_cut_frame{0xFFFFFFFFu};
inline std::atomic<uint64_t> g_view_cut_frames{0}, g_jump_cut_frames{0}, g_late_cut_frames{0};
inline std::atomic<uint64_t> g_updates_at_once{0};  // the cuts' frames that updated the probes at once
inline std::atomic<int> g_test_cut_in{0};           // presents until it
// Hair pixels (G-buffer B's shading model) where our scene's camera ray finds no character taken as a character's
// (tests, CaptureSequence toggle hair_kind=1; RecordPixelLight's details bit 7).
inline std::atomic<bool> g_rr_hair_kind{false};
// The RR form's character and detail rays each its own white noise as before build 40 (tests, CaptureSequence toggle
// rr_white=1; build 40 spreads a pixel's rays over the hemisphere: surface_rays.hlsli, RayDirectionStratified).
inline std::atomic<bool> g_rr_white{false};
// The characters' open directions apart (build 41, session 74: their faces blotched while the camera turned, our
// ambient light's noise where RR keeps little history; probes.hlsl, PixelLightExtra): RrCharacterFarLookups (0-60, a
// multiple of 4; 12, the default) directions over the hemisphere, each asked whether it is open within the reach and,
// open, given the far field at its end; their rays (RrCharacterRays of those directions) bring only what they meet
// within it. The same light, skin's noise a third of build 40's (capture 8760), +0.6 ms there. 0: their rays alone,
// as before (CaptureSequence toggle rr_far=N for an A/B).
inline std::atomic<uint32_t> g_rr_far_lookups{12};
// Build 49: RrCharacterOpenTests (0-60, a multiple of 4; 0, the default: twice RrCharacterFarLookups, 24) directions
// asked whether they are open within the reach, of which RrCharacterFarLookups of the open ones take the far field and
// RrCharacterRays of the closed ones are traced: the open and closed shares from all of them. With the characters'
// contact (RrFormContact 2) 24 kept skin's noise at build 48's on 8760 for +0.94 ms there (+0.53 ms on Kalm); 12, 1.4x
// the noise for +0.37 ms (CaptureSequence toggle open_tests=N for an A/B).
inline std::atomic<uint32_t> g_rr_open_tests{0};
// RrFarKey (tests; 223, VK_OEM_8, no key of a US keyboard, in the test sessions' ini; 0: none) switches the characters
// between those open directions and build 40's form, their four rays alone (an open A/B in motion: the overlay's RR
// form line names the state).
inline std::atomic<bool> g_rr_far_on{true};
inline int g_rr_far_key = 0;
// Native in-addon swapchain A/B frame capturer (frame_capture.hpp): CaptureKey starts or cancels CaptureSequence into
// DumpFolder without needing an external screen grabber or synthetic keypresses.
inline int g_capture_key = 0;
// UnfitSnapshots (tests): at most this many times a run, when our scene stops fitting the view, the swapchain's frame
// goes to DumpFolder's unfit folder and a depth check starts (0: never).
inline int g_unfit_snapshots = 0;
inline std::string g_capture_sequence;
inline ff7rt::frame_capture::Recorder g_frame_capture;
inline bool RrForm(uint32_t effect) {
  return (g_rr_effects & effect) != 0 && g_rr_form.load(std::memory_order_relaxed);
}
inline uint32_t AoRayCount() {
  if (!RrForm(kRrAo)) return g_ao_rays;
  if (const uint32_t rays = g_rr_ao_rays.load(std::memory_order_relaxed)) return rays;
  return Profile().UsesQuality(lighting::kAo) ? 2u : 1u;
}

// Whether ours replace the game's reflections now (when our ambient light is on): not before a composite clone with the
// specular path is made (no composite would take what the rays bring).
inline bool ReflectionsWanted() {
  return ReflectionsOn() && !g_reflections_failed.load(std::memory_order_relaxed) &&
         g_specular_clones.load(std::memory_order_relaxed) > 0;
}

// Single source of truth for which ambient engine writes B at SampleGI and which composite clone consumes it.
inline AmbientEngine ActiveAmbientEngine() {
  if (!NeedsProbes() || !g_gi_ready.load(std::memory_order_relaxed) || !g_probes_ready.load(std::memory_order_relaxed))
    return AmbientEngine::kOff;
  if (!GiOn() && WaterOnlyActive()) return AmbientEngine::kWaterOnly;
  if (!GiOn()) return ReflectionsWanted() ? AmbientEngine::kReflectionsOnly : AmbientEngine::kOff;
  if (!RrForm(kRrAmbient) || ActiveQuality() < kQualityMedium) return AmbientEngine::kProbesOnly;
  if (PathTracedActive() && g_path_indirect.load(std::memory_order_relaxed) && ReflectionsWanted())
    return AmbientEngine::kPathIndirect;
  return AmbientEngine::kHybridRr;
}

// True when our ambient pass writes raw occlusion-aware irradiance into B (composite must use Mode::kOurs, no SSAO).
inline bool CompositeUsesOursClone() {
  const AmbientEngine engine = ActiveAmbientEngine();
  return engine == AmbientEngine::kPathIndirect || engine == AmbientEngine::kHybridRr;
}

// True when DDGI probes light the picture directly (AO adapts its radius to the active cascade spacing).
inline bool ProbesLight() {
  return ActiveAmbientEngine() == AmbientEngine::kProbesOnly && g_sky_known.load(std::memory_order_relaxed);
}

// The sun our light shines (step 2a): its DeferredLightUniforms' Color (lux) and Direction (toward it), read on the CPU
// at each of its light draws (whether our sun pass runs or not); seen once any was read.
struct SunLight {
  float color[3] = {};
  float to_sun[3] = {0, 0, 1};
  float rows[28] = {};                // full 112-byte DeferredLightUniforms (stage 7: GameSunRadiance + SourceRadius)
  ff7rt::SunScale scale;              // what the game leaves of it in this view
  uint32_t view_frame = 0xFFFFFFFFu;  // the View's frame it was drawn in (all ones: not known)
  uint64_t last_present = 0;
  bool seen = false;
};

inline std::mutex g_sun_light_mutex;

inline SunLight g_sun_light;

// What the game leaves of its sun, for the log.
inline std::string SunScaleLine(const ff7rt::SunScale& s) {
  if (!s.known) return "What the game scales it by is not known.";
  char line[200];
  snprintf(line, sizeof(line),
           "The game scales its sun by %.2f on the surfaces marked for it, by %.2f in %d fog "
           "region%s%s.",
           s.marked, s.Mean(), s.regions, s.regions == 1 ? "" : "s", s.regions > 1 ? " (the mean)" : "");
  return line;
}

// Our sun goes by the game's fog regions (sun_scale.hlsli); 0, the toggle sun_scaled: as if there were none.
inline std::atomic<bool> g_sun_scaled{true};
inline std::atomic<uint64_t> g_whole_suns{0};  // the game's sun draws without the artists' dimmer (DrawWholeSun)

inline uint64_t Now() {
  LARGE_INTEGER value;
  QueryPerformanceCounter(&value);
  return static_cast<uint64_t>(value.QuadPart);
}

// Our callbacks' time by kind (the log's line per window): a pipeline's creation, a culling chain dispatch, a base
// pass or masked prepass dispatch, a character's or prop's draw, the light draws (the AO texture's first reader, the
// sun's draw), a list's close, its submission, the present. The manager's own times under its lock are in its report.
enum CallbackKind : int {
  kCbPipeline,
  kCbChain,
  kCbEnvironment,
  kCbDraw,
  kCbLight,
  kCbClose,
  kCbSubmit,
  kCbPresent,
  kCbKinds
};

inline std::atomic<uint64_t> g_callback_ticks[kCbKinds];
// The light draws' callbacks one by one (the spikes' line: which of them a spike's time went to): SampleGI's dispatch
// (our ambient light), the composites (our reflections' resolve and the direct light's), the sun's draw, the local
// lights' draws, the AO texture's first reader.
enum LightPart : int { kLightSampleGi, kLightComposite, kLightSun, kLightLocal, kLightAo, kLightParts };
inline std::atomic<uint64_t> g_light_ticks[kLightParts];
// And SampleGI's callback by its steps: the bindings found and the game's dispatch, the view's scene (AtGiPass), the
// fit's judgement, the lamps' update, the sky and the probes' passes, the pixels' passes, the rest (the reflections'
// and the direct light's buffers made, the game's state put back).
enum GiStep : int { kGiSetup, kGiScene, kGiFit, kGiLamps, kGiProbes, kGiPixels, kGiRest, kGiSteps };
inline std::atomic<uint64_t> g_gi_step_ticks[kGiSteps];

// A frame's values for the frame-time spikes (frame_spikes.hpp; OnPresent): 0 our callbacks' time (ms), then each
// kind's, then the capture's work in the frame.
enum SpikeValue : int {
  kSpikeBlas = 1 + kCbKinds,  // the environment's BLAS builds
  kSpikeBlasTriangles,
  kSpikeSectionsBuilt,  // the characters' and props'
  kSpikeSectionsRefit,
  kSpikeCharactersBuilt,
  kSpikeDrawsStaged,
  kSpikeStageBytes,
  kSpikeSwaps,  // environment generations put in use
  kSpikeDraws,  // character and prop sections drawn
  kSpikeLight,  // the light draws' time by callback (kLightParts values, ms)
  // The capture's scene step inside them (Manager::AtLightDraw, ms): waiting for its lock, this list's own draws
  // staged, the batch of the view's kept draws (their BLAS builds and refits), the scene's instances and TLAS.
  kSpikeSceneWait = kSpikeLight + kLightParts,
  kSpikeSceneOwn,
  kSpikeSceneBatch,
  kSpikeSceneBuild,
  kSpikeGiStep,  // SampleGI's callback by its steps (kGiSteps values, ms)
  // The game's pipelines made (OnInitPipeline's count), and what their shaders cost all our parts: containers parsed
  // by dxcompiler and name searches, each with its ms (common/dxc.hpp: what was not remembered).
  kSpikePipelines = kSpikeGiStep + kGiSteps,
  kSpikeParses,
  kSpikeParseMs,
  kSpikeSearches,
  kSpikeSearchMs,
  kSpikeValues
};
inline std::atomic<uint64_t> g_pipelines_made{0};

struct Timer {
  explicit Timer(CallbackKind k, int light_part = -1) : kind(k), part(light_part), start(Now()) {}
  ~Timer() {
    const uint64_t ticks = Now() - start;
    g_callback_ticks[kind].fetch_add(ticks, std::memory_order_relaxed);
    if (part >= 0) g_light_ticks[part].fetch_add(ticks, std::memory_order_relaxed);
  }
  CallbackKind kind;
  int part;
  uint64_t start;
};

// SampleGI's steps: Done(step) gives the step the time since the last one.
struct GiStepClock {
  void Done(GiStep step) {
    const uint64_t now = Now();
    g_gi_step_ticks[step].fetch_add(now - last, std::memory_order_relaxed);
    last = now;
  }
  uint64_t last = Now();
};

// The character and GPU scene draws' kinds and layouts (Draw, DrawLayout) are draw_pipelines.hpp's.
using ff7rt::Draw;
using ff7rt::DrawLayout;

// Where our passes read the game's bindings at a light draw: its pixel shader's scene depth, G-buffers A and B, View
// and (the sun's) DeferredLightUniforms; and G-buffer C when it binds it (stage 4: the sections' albedo sampled there).
// 0xFF: not bound by that shader.
struct LightLayout {
  ff7r::Binding depth{0xFF, 0}, gbuffer_a{0xFF, 0}, gbuffer_b{0xFF, 0}, view{0xFF, 0}, light{0xFF, 0};
  ff7r::Binding gbuffer_c{0xFF, 0}, gbuffer_d{0xFF, 0}, gbuffer_e{0xFF, 0}, ao{0xFF, 0}, thin_film{0xFF, 0};
  bool has_direct_inputs() const {
    return depth.reg != 0xFF && gbuffer_a.reg != 0xFF && gbuffer_b.reg != 0xFF && gbuffer_c.reg != 0xFF &&
           gbuffer_d.reg != 0xFF && gbuffer_e.reg != 0xFF && ao.reg != 0xFF && thin_film.reg != 0xFF;
  }
};

// Which of the game's blurs before its upscaler a pipeline starts (blur_guide.hpp).
enum class Blur : uint8_t { none, depth_of_field, motion };

struct PipelineInfo {
  std::array<uint64_t, 2> mesh_digest{};
  uint32_t uv_sets = 0;  // verified half2 entries per vertex for this mesh shader
  ff7rt::PassKind pass = ff7rt::PassKind::kNone;
  Draw draw = Draw::none;
  uint64_t material = 0;      // a draw's pixel shader, the first half of its digest (the check's notes name it)
  bool meshlet_prop = false;  // opaque LocalVF prepass
  bool shadow_depth = false;  // a shadow depth pass's vertex shader (binds ShadowDepthPass)
  bool albedo = false;        // a base pass whose pixel shader binds the materials (stage 4: kAlbedo)
  // A shadow mesh pass (kShadowMesh): the register of its MassiveEnvironmentCullingGroups, and whether it binds the
  // texture coordinates.
  uint32_t groups_register = 2;
  bool texcoords = true;
  bool sun_projection = false;  // projects the sun's shadow maps into the light attenuation texture's .x and .y
  // One of its passes is that of the map of the whole level (sun_map.hpp): what it binds. The others are the cascades':
  // where their $Globals is, when it says how deep in the view they fade out (sun_map::kFadeFromAt).
  ff7rt::sun_map::Bindings level_shadow;
  ff7r::Binding cascade_globals{0xFF, 0};
  bool local_projection = false;  // projects a local light's shadow map into the light attenuation texture's .z and .w
  bool sun_light = false;         // the sun's light draw: a full-screen rectangle with the deferred light pixel shader
  bool sun_scaled = false;        // and its View holds what the game scales the sun by (sun_scale.hlsli)
  bool judge_layout = false;      // `lighting` has the scene depth and the View of one of these draws (JudgeForLights)
  // Stage 3: the game's AO resolve (ResolvePS: NakedTexture and BlurredTexture -> RT0 the AO texture), and a reader of
  // the AO texture (a pixel shader with ScreenSpaceAOTexture, a compute shader with AmbientOcclusionTexture), whose
  // `lighting` is known (ao_layout: its scene depth, G-buffers and View) when our pass can run at its draw.
  bool ao_resolve = false, ao_reader = false, ao_layout = false;
  // The game's AO main draw (8760's 30935: HistoryTexture and CHZBTexture -> NakedTexture) and what may be one of the
  // blurs between it and the resolve (a rectangle reading SourceTexture), for skip_ao (taken only between the two).
  bool ao_main = false, ao_blur = false;
  DrawLayout layout;
  LightLayout lighting;  // the sun's light draw's, or an AO reader's
  // Stage 5: the game's ambient composite (composite::IsComposite) and our clone of its pipeline with its shader
  // patched (0: none, refused or Gi off), bound in its place while ours is on; SampleGI, which writes
  // EnvironmentIrradianceB, and the register of B's UAV in it, through which our pass writes B.
  bool composite = false;
  ff7r::Binding composite_out{0xFF, 0};  // OutTextureColor UAV (stage 7: direct_light writes SceneColor directly)
  LightLayout composite_direct;  // Composite's own Depth/GBufferA-E/AO/ThinFilm SRVs (same heap as OutTextureColor)
  uint64_t clone = 0;            // Mode::kProbes: DDGI probes alone (keeps composite AO)
  uint64_t clone_ours = 0;       // Mode::kOurs: PathIndirect / RR-form per-pixel indirect (occlusion already traced)
  // Stage 6: each clone patched for the specular path too (composite_patch.hpp: SSR's alpha above 1.5 ours, taken
  // whole).
  bool clone_reflects = false, clone_ours_reflects = false;
  // The game's SSR draw (ScreenSpaceReflectionsPS: SSRParams, HZBUvFactorAndInvFactor, HZB and SceneColor): its render
  // target is the ScreenSpaceReflectionsTexture the composite reads; its pixel shader's scene depth, G-buffers A and B
  // and motion vectors (GBufferVelocityTexture), which our reflections' passes at the composite read ("Reflections in
  // motion", C), when it declares them all.
  bool ssr = false, ssr_inputs = false;
  ff7r::Binding ssr_depth{0xFF, 0}, ssr_gbuffer_a{0xFF, 0}, ssr_gbuffer_b{0xFF, 0}, ssr_velocity{0xFF, 0};
  bool sample_gi = false;
  ff7r::Binding gi_b{0xFF, 0};
  uint32_t gi_group[2] = {0, 0};  // SampleGI's thread group size, x and y: our pass covers the pixels its groups do
  // Step 2a, our first light at SampleGI's dispatch: SampleGI's scene depth, G-buffers A and B and View, and whether
  // its View has what our light reads (view_layout.h, with PreExposure).
  ff7r::Binding gi_depth{0xFF, 0}, gi_gbuffer_a{0xFF, 0}, gi_gbuffer_b{0xFF, 0}, gi_view{0xFF, 0};
  ff7r::Binding gi_gbuffer_d{0xFF, 0};  // for hair, which does without if it is not there
  bool gi_light = false;
  // The game's pass that adds its mist up along the view, whose volumes our mirrors' mist is taken from (mist.hpp).
  bool mist = false;
  ff7rt::mist::Bindings mist_at;
  bool gi_view_clip = false;  // its View holds View_TranslatedWorldToClip at +0 (the lamps' frustum)
  // SampleGI's View, or a light draw's (lighting), holds View_CameraCut where view_layout.h has it (FramesSinceCut).
  bool view_cut = false;
  // Stage 5's lamps (docs/plan.md, "Lamps"): a local light's draw (game_passes.hpp, MatchesLocalLight), the register
  // of its DeferredLightUniforms, and whether its pixel shader bindings (Depth, GBufferA/B, View,
  // DeferredLightUniforms) are known for our local-light shadow passes (lighting).
  bool local_light = false;
  bool local_layout = false;
  ff7r::Binding light_uniforms{0xFF, 0};
  ff7r::Binding lamp_pattern{0xFF, 0};
  // Ray-traced water reflections (TranslucentBasePass inline HZB SSR): G-buffer clone + reflect clone + cloned RS.
  bool water = false;
  uint32_t water_pending = 0;  // serial while the two pipeline clones are being built
  uint64_t water_gbuf_pso = 0;
  uint64_t water_reflect_pso = 0;
  uint64_t water_reflect_layout = 0;
  uint32_t water_reflect_param = 0;
  // The game's subsurface pass's recombine draw (8760: 36259; sss_guide.hpp): its pixel shader's scene colour before
  // the pass (SubsurfaceInput0) and G-buffers B and C, which our pass reads right after the draw.
  bool subsurface = false;
  ff7r::Binding subsurface_before{0xFF, 0}, subsurface_gbuffer_b{0xFF, 0}, subsurface_gbuffer_c{0xFF, 0};
  // The first pass of one of the game's blurs before its upscaler (blur_guide.hpp), and the colour it reads: a
  // cutscene's depth of field (20426: the dispatch 8124) or the motion blur (its two draws 8225 and 8232).
  // The motion blur's other textures and its constants: what motion_blur.hpp makes it of again.
  Blur blur = Blur::none;
  ff7r::Binding blur_reads{0xFF, 0}, blur_flat{0xFF, 0}, blur_tile{0xFF, 0}, blur_globals{0xFF, 0};
};

inline std::shared_mutex g_pipelines_mutex;

inline std::unordered_map<uint64_t, PipelineInfo> g_pipelines;
inline std::atomic<uint64_t> g_pipelines_generation{1};  // bumped on insert/erase to invalidate per-list caches

inline std::atomic<uint32_t> g_known_passes[ff7rt::kPassKinds];

inline std::atomic<uint32_t> g_known_draws[3];

inline std::atomic<uint32_t> g_known_shadow_depth{0};

inline std::atomic<uint32_t> g_known_sun_projections{0}, g_known_sun_lights{0}, g_sun_layouts_unknown{0};

inline std::atomic<uint32_t> g_known_ao_resolves{0}, g_known_ao_readers{0}, g_ao_layouts_unknown{0};
inline std::atomic<uint32_t> g_known_ao_mains{0};  // the game's AO main draw's pipelines (skip_ao)

inline std::atomic<uint32_t> g_unmatched{0};  // shaders with an environment pass's names whose declarations differ

inline std::mutex g_unmatched_mutex;

inline std::string g_unmatched_why;

inline std::atomic<uint32_t> g_draw_layouts_unknown{0};

struct RootBuffer {
  descriptor_type type = descriptor_type::sampler;  // sampler = not set
  buffer_range range = {};
  bool opaque = false;  // set by the game to a descriptor we cannot put back
};

struct Bound {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
  std::vector<RootBuffer> buffers;
  std::vector<std::vector<uint32_t>> constants;

  void Use(pipeline_layout l) {
    if (layout == l) return;
    layout = l;
    tables.clear();
    buffers.clear();
    constants.clear();
  }
  // At a list's reset: nothing bound, the vectors' storage kept (session 25: made anew at every reset, they were
  // regrown on the RHI thread every frame).
  void Reset() {
    layout = {0};
    tables.clear();
    buffers.clear();
    constants.clear();
  }
};

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  mesh_views::Recording transfers;
  bool usable = false;  // a direct or compute list (not a bundle or copy list)
  bool live = false;    // g_ours_live at the list's creation or reset: ours follow and record in it
  PipelineInfo current;
  bool current_known = false;
  uint64_t current_pipeline = 0;
  // Direct-mapped per-list pipeline lookup cache (invalidated when g_pipelines_generation changes).
  uint64_t pipeline_cache_gen = 0;
  struct PipelineCacheEntry {
    uint64_t handle = 0;
    bool known = false;
    PipelineInfo info;
  };
  static constexpr size_t kPipelineCacheMask = 15;
  PipelineCacheEntry pipeline_cache[kPipelineCacheMask + 1];
  // Per-list descriptor heap GPU-handle range cache (avoids ReShade's locked get_descriptor_heap_offset per draw).
  struct HeapRange {
    ID3D12DescriptorHeap* heap = nullptr;
    uint64_t start = 0, end = 0;
  };
  HeapRange heap_cache[4] = {};
  uint32_t heap_cache_count = 0;
  // Per-list upload buffer readability cache for ReadUploaded (NoteLamp / ViewIdentityOf).
  struct UploadCacheEntry {
    ID3D12Resource* resource = nullptr;
    uint64_t width = 0;
    bool readable = false;
  };
  UploadCacheEntry upload_cache[4] = {};
  uint32_t upload_cache_count = 0;
  // The batch of the list's last culling dispatch: its index and the groups it holds (0: not known). The LOD and
  // meshlet passes after it work on the same.
  uint32_t batch_index = 0, batch_held = 0;
  // Per-list resolved draw-binding cache keyed by (pipeline, layout) (avoids layout scans per draw).
  struct DrawBindCache {
    uint64_t pipeline = 0, layout = 0;
    ff7r::Layouts::Slot srv = {}, mask = {}, strands = {}, strands_where = {}, uvs = {};
    uint32_t view_param = 0xFFFFFFFFu, primitive_param = 0xFFFFFFFFu, factory_param = 0xFFFFFFFFu;
    bool has_srv = false, has_mask = false, has_strands = false, has_strands_where = false, has_uvs = false;
  };
  DrawBindCache draw_bind_cache[8] = {};
  uint32_t draw_bind_next = 0;
  uint64_t lamp_bind_pipeline = 0, lamp_bind_layout = 0;
  uint32_t lamp_bind_param = 0xFFFFFFFFu;
  Bound graphics;
  Bound compute;
  uint64_t dsv = 0;             // the depth-stencil view bound for drawing
  uint32_t render_targets = 0;  // bound for drawing (the base pass binds the G-buffer: seven)
  uint32_t rtv_count = 0;       // the render target views as bound (CPU descriptor handles), for our passes
  uint64_t rtvs[8] = {};
  bool in_render_pass = false;
  D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;  // as set in this list
  // The viewports and scissor rectangles as set in this list (counts 0: not set), for our AO pass to put back.
  uint32_t viewport_count = 0, scissor_count = 0;
  D3D12_VIEWPORT viewports[16] = {};
  D3D12_RECT scissors[16] = {};
  // The light attenuation texture: the render target of the sun's and local lights' shadow projections in this list,
  // its state followed through the list's barriers from there. `local_attenuation_pending` is set by a local shadow
  // projection (mask 0xC, or mask 0x3 after the sun's draw) and consumed by the immediately following local-light draw.
  ID3D12Resource* attenuation = nullptr;
  D3D12_RESOURCE_STATES attenuation_state = D3D12_RESOURCE_STATE_COMMON;
  bool local_attenuation_pending = false;
  bool sun_drawn_in_list = false;
  bool sun_noted_in_list = false;
  SunLight list_sun;
  // The AO texture: RT0 of the game's AO resolve in this list, its state followed through the list's barriers from
  // there, and the resolve's viewport (what it wrote); pending until the first reader after the resolve (our AO pass
  // runs there once).
  ID3D12Resource* ao = nullptr;
  D3D12_RESOURCE_STATES ao_state = D3D12_RESOURCE_STATE_COMMON;
  D3D12_VIEWPORT ao_viewport = {};
  bool ao_pending = false;
  bool ao_chain_skipped = false;  // skip_ao: the game's AO main draw under the predicate in this list, its blurs and
                                  // resolve next
  // skip_shadows 2 and 3: the depth target last asked about, and whose it is (1 the sun's atlas, 2 a lamp's map).
  uint64_t shadow_dsv = 0;
  uint8_t shadow_dsv_kind = 0;
  // The last View constant buffer read in this list (a base pass dispatch's, a character's or prop's, the sun's) and
  // the frame and view it belongs to (ViewIdentityOf: read once per address).
  uint64_t view_address = 0, view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
  float view_pre_exposure = 0;  // its View_PreExposure (0 when not read)
  float view_camera[3] = {};    // its camera's world point (View_TranslatedWorldCameraOrigin - View_PreViewTranslation)
  uint32_t view_size[2] = {};   // its rect (0 when not read)
  float view_clip[16] = {};     // View_TranslatedWorldToClip (row-major, for CullSphere scissor projection)
  float view_pre_translation[3] = {};
  bool view_clip_valid = false;
  // The view and frame whose scene's fit this list judged last (scene_fit.hpp): once per view and frame in a list,
  // before the first of our passes that lights it.
  uint64_t fit_view_key = 0;
  uint32_t fit_frame = 0xFFFFFFFFu;
  // The same of its body marks (scene_fit.hpp, RecordMarks).
  uint64_t marks_view_key = 0;
  uint32_t marks_frame = 0xFFFFFFFFu;
  // The game's base colour as a light's draw of that view and frame had it bound (NoteColour).
  D3D12_GPU_DESCRIPTOR_HANDLE colour = {};
  uint64_t colour_view_key = 0;
  uint32_t colour_frame = 0xFFFFFFFFu;
  struct VertexBuffer {
    uint64_t buffer = 0, offset = 0;
    uint32_t stride = 0;
    uint64_t gpu_va = 0, buffer_size = 0;
    bool resolved = false;
  };
  VertexBuffer vertex_buffers[16];
  VertexBuffer index_buffer;  // stride: the index size
  ff7rt::capture::ListWork work;
  // The lamps this list's local light draws drew (their uniforms read at the draws), taken at its SampleGI.
  std::vector<ff7rt::lamps::Lamp> drawn_lamps;
  // Stage 6: the SSR texture (RT0 of the game's SSR draw in this list, its state followed through the list's barriers
  // from there), and our reflections' rays recorded at this list's SampleGI with their inputs, for the composite.
  ID3D12Resource* ssr_texture = nullptr;
  D3D12_RESOURCE_STATES ssr_state = D3D12_RESOURCE_STATE_COMMON;
  // The SSR draw's descriptors of the scene depth, G-buffers A and B and the motion vectors (0: not found).
  D3D12_GPU_DESCRIPTOR_HANDLE ssr_depth{}, ssr_gbuffer_a{}, ssr_gbuffer_b{}, ssr_velocity{};
  bool reflections_pending = false;
  bool reflections_skip_rays = false;  // The joint indirect pass already wrote reflections::Buffer() at SampleGI
  ff7rt::gi::LightInputs reflections_in;
  ff7rt::reflections::Settings reflections_settings;
  // Stage 7 item 3 (PathTraced): whether we skipped light draws under ReplaceWhereFits, and pending direct_light pass
  // inputs for AtComposite (reads G-buffer/AO/ThinFilm/OutTextureColor directly from Composite's own bound heap).
  bool direct_skipped_lights = false;
  // Whether they are ours in this view (its size, or none), asked at the first of them and kept for the rest: a present
  // between two of them moves the clock.
  bool direct_view_asked = false;
  lighting::DirectView direct_view;
  uint32_t direct_lights = 0;  // which of them (DirectLights)
  // Our scene judged against the view before the first of them (JudgeForLights): asked, and done.
  bool direct_judge_asked = false, direct_judged = false;
  bool direct_pending = false;
  bool direct_sized = false;
  bool material_pending = false;  // learn surface colours even with sun and AO disabled
  bool direct_has_sun = false;
  float direct_sun_rows[28] = {};
  bool direct_sun_scaled = false;  // PipelineInfo::sun_scaled of its draw
  ff7rt::gi::LightInputs direct_in;
  D3D12_GPU_VIRTUAL_ADDRESS direct_remap = 0;
  uint32_t direct_prev_lamps = 0;
  uint32_t direct_frame = 0;
  bool direct_cut = false;  // g_new_shot at that frame's SampleGI
};
inline thread_local WaterIndirect<command_list> t_water_indirect;

inline CommandListData* DataOf(command_list* cmd_list) {
  return ff7r::OwnData<CommandListData>::Of(cmd_list);
}

inline std::atomic<uint64_t> g_runs[ff7rt::kPassKinds];

inline std::atomic<uint64_t> g_draws[3];

inline std::atomic<uint64_t> g_restores{0};

// Replays of kept mesh pass surveys before a compute dispatch of the game's (ReplayKept, addon_passes_env.cpp) that
// recorded work and put the game's compute state back.
inline std::atomic<uint64_t> g_replays{0};
// Surveyed batches whose count of groups was read (all of them are taken), and those it was not (the drawn ones alone).
inline std::atomic<uint64_t> g_batches_held{0}, g_batches_drawn{0};
// The last batch whose count was not read (HeldGroups): the pass and the step that failed, its number.
inline std::atomic<uint64_t> g_batch_unread{0};

inline std::atomic<uint64_t> g_skipped_restore{0};

inline std::atomic<uint64_t> g_skipped_bindings{0};

inline std::mutex g_skip_mutex;

inline std::string g_skip_why;

inline std::atomic<uint64_t> g_view_frames_unread{0};  // Views not CPU-readable (ViewIdentityOf, addon_passes.cpp)

inline std::atomic<uint64_t> g_draws_recorded{0};

inline std::atomic<uint64_t> g_draws_skipped{0};

inline std::atomic<uint64_t> g_draws_not_casting{0};  // recorded draws whose section no shadow pass draws

inline std::atomic<uint64_t> g_draws_shadow{0};  // recorded draws of the shadow passes (casters, in view or not)

inline std::atomic<uint64_t> g_draws_noncasting_left_out{0};  // base pass draws of non-casters with no check wanted

// What casts the game's shadows (docs/recon.md, "What casts the game's shadows"): the sections (index buffer, first
// index, index count) its shadow depth passes draw. A base pass section none of them drew stays out of our sun's
// rays, as the game leaves it out of its shadow maps (faces, eyes, lashes, its lamp posts). Kept for the session:
// a frame's shadow passes may be recorded after its base pass, on other threads.
inline std::mutex g_casters_mutex;

inline std::unordered_set<uint64_t> g_casters;

// Lock-free open-addressed read cache in front of g_casters (keys are never erased): 0 = empty (section key 0 is put
// in as 1).
inline constexpr size_t kCasterTableMask = 16383;
inline std::atomic<uint64_t> g_caster_table[kCasterTableMask + 1];
inline std::atomic<bool> g_caster_table_overflow{false};
inline std::atomic<bool> g_casters_nonempty{false};

inline std::atomic<uint64_t> g_caster_draws{0};

// Shadow depth draws whose pipeline is no character's or prop's (draw_pipelines.hpp), so not taken: in the log, to show
// a kind of caster we do not take (session 16: every character's, until their shaders were known by BoneMatrices).
inline std::atomic<uint64_t> g_shadow_draws_other{0};

inline std::atomic<uint64_t> g_draws_masked{0};  // recorded draws given their mask

inline std::mutex g_draw_skip_mutex;

inline std::string g_draw_skip_why;

inline std::atomic<uint64_t> g_sun_projection_draws{0}, g_sun_draws{0}, g_sun_passes{0}, g_sun_skipped{0};

inline std::mutex g_sun_skip_mutex;

inline std::string g_sun_skip_why;

inline std::atomic<uint32_t> g_known_local_projections{0};
inline std::atomic<uint64_t> g_local_projection_draws{0}, g_local_shadowed_draws{0}, g_local_passes{0},
    g_local_unshadowed_passes{0}, g_local_skipped{0};
inline std::mutex g_local_skip_mutex;
inline std::string g_local_skip_why;

// Stage 3: the game's AO resolves, the first readers after them (our passes run there), our passes, and those skipped.
inline std::atomic<uint64_t> g_ao_resolves{0}, g_ao_first_readers{0}, g_ao_passes{0}, g_ao_skipped{0};

inline std::mutex g_ao_skip_mutex;

inline std::string g_ao_skip_why;

// Stage 5: SampleGI's dispatches, our passes there, those skipped (the last reason) and the clone's binds.
inline std::atomic<uint64_t> g_sample_gi_dispatches{0}, g_gi_passes{0}, g_gi_skipped{0}, g_clone_binds{0};
// The latest SampleGI pipelines (OnInitPipeline), whose binds count the world's frames before ours start
// (OnBindPipeline; FollowRayReconstruction reads the count).
inline std::atomic<uint64_t> g_sample_gi_pipelines[4] = {};
inline bool IsSampleGiPipeline(uint64_t handle) {
  if (handle == 0) return false;
  for (const auto& p : g_sample_gi_pipelines)
    if (p.load(std::memory_order_relaxed) == handle) return true;
  return false;
}

// Stage 5's lamps (docs/plan.md, "Lamps"): the local light pipelines known and refused, their draws and the reads of
// their uniforms that failed; the kept list (updated at SampleGI's dispatch while the probes light) and the window's
// most lamps drawn and kept, its drops; the lamps logged once each (at most kLampsLogged); whether the probes light by
// them (the ini's ProbesLamps).
inline std::atomic<uint32_t> g_known_local_lights{0}, g_local_light_layouts_unknown{0};
inline std::atomic<uint64_t> g_lamp_draws{0}, g_lamp_reads_failed{0};
inline std::atomic<uint64_t> g_patterns_saved{0}, g_patterns_failed{0};
inline ff7rt::lamps::PatternSlots g_lamp_patterns;  // under g_screen_mutex
inline std::mutex g_lamps_mutex;
inline ff7rt::lamps::KeptList g_kept_lamps;
inline ff7rt::lamp_scan::FoundLamps g_found_lamps;  // what glows in the picture and has no lamp of the game's
inline std::atomic<bool> g_scan_ready{false};
inline std::atomic<uint64_t> g_lamp_scans{0};
struct LampWindow {
  uint32_t updates = 0, most_drawn = 0, most_kept = 0, dropped_in_view = 0, dropped_far = 0, dropped_old = 0, over = 0,
           no_frustum = 0;
  uint32_t most_marked = 0, most_gone = 0;           // lamps build 4: the kept list's marks
  uint32_t most_fading_in = 0, most_fading_out = 0;  // build 47: lamps given with part of their colour
  // lamps::Settings::sure_share: the lamps that came, those of them at once with the view, and the new views;
  // move_near's found moved, and studio_radius's let go with their shot.
  uint32_t came = 0, came_at_once = 0, new_views = 0, moved = 0, dropped_shot = 0;
  // Build 45: their grid (lamps::GridStats): the most entries, the most lamps in a cell, whose own light reaches one
  // and that bring one light beside it, the updates whose grid was coarsened to fit and those with none (every lamp
  // tested at every hit), the largest cell (cm).
  // The finer one round the camera: its entries, the most in a cell, the fewest cells a side (0: once it was left out).
  uint32_t grid_near = 0, grid_near_lifted = 0, grid_near_side = ~0u;
  uint32_t grid_entries = 0, grid_most = 0, grid_most_own = 0, grid_most_lifted = 0, grid_coarsened = 0, grid_none = 0;
  float grid_cell = 0;
  // lamps::Settings::lift: the most lamps given light beside their own, the strongest of them (cd), the last white.
  uint32_t most_lifted = 0;
  float strongest = 0, white = 0;
  // The scans read, the most lamps given of what they found, and the most of those that are only copies of one.
  uint32_t scans = 0, most_cells = 0, most_found = 0, most_copies = 0;
  // The lamps asked for their copies, those of them that are the environment's or a prop we know, and those that have
  // any.
  uint32_t asked = 0, environments = 0, props = 0, with_copies = 0;
};
inline LampWindow g_lamp_window;
// The bounce cache's health (probes::Health; 2026-12-11, a hall run whose environment whitened): the window's frames
// the GPU finished, summed for the log's line (NoteHealth, addon_passes_gi.cpp; under g_health_mutex).
struct HealthWindow {
  uint32_t frames = 0, runs = 0;  // runs: of a line a frame, begun at a jump of our light
  uint64_t pixels = 0, pixels_bright = 0, cells_jumped = 0, unfinite = 0, injected_capped = 0;
  uint64_t cells = 0, told = 0, found = 0;  // (the cells whose light changes: bounce_watch.hlsli)
  double pixel_sum = 0, white_sum = 0, ratio_most = 0;
  float eye = 1, eye_open = 1, eye_sees = 0, eye_least = 1e9f, eye_most = 0;
  float pixel_most = 0, cell_most = 0, direct_most = 0, bounced_most = 0, emission_most = 0, lamps_most = 0;
};
inline std::mutex g_health_mutex;
inline HealthWindow g_health_window;
inline std::vector<ff7rt::lamps::Lamp> g_lamps_logged;
// LampLog: 1, a line for each lamp of g_lamps_logged as it comes (session 112: 210-220 at a route's first turn, read
// by no tool; for test sessions); 2, also every lamp given at each new shot, whether the game draws it there; 3, also
// what every update was given, as lamps::Recorded, a file a window of the log's (with a DumpFolder).
inline int g_lamp_log = 0;
inline std::vector<uint8_t> g_lamps_recorded;  // (under g_lamps_mutex)
constexpr size_t kLampsLogged = 256;
constexpr size_t kLampsRecordedMost = 64u << 20;  // bytes waiting for the log's thread
inline bool g_probes_lamps = false;
inline int g_lamps_memory = 0;  // the ini's LampsMemory (build 65): 0 the device decides, 1 copied, 2 system

inline std::mutex g_gi_mutex;

inline std::string g_composite_why, g_gi_skip_why;
inline std::atomic<uint32_t> g_mist_fills{0};  // the frames whose mist our mirrors had, and why others had none
inline std::string g_mist_why = "its pass has not been seen";
// The last view's exposure, for the log.
inline std::atomic<float> g_view_exposure{0};
// Where the last view's camera stood (world, cm) and looked, for the log: tools/drive.py turns it by that.
inline std::atomic<float> g_view_camera[6];

// Whether rays start over our own copy of a surface where that stands before the drawn one (ray_lift.hlsl). The capture
// toggle ray_lift.
inline std::atomic<bool> g_ray_lifts{true};
// The least size on screen of what our scenes hold of the environment, in percent of the game's own (0: every size;
// capture::Manager::SetLeastSize). The capture toggle sizes.
inline std::atomic<int> g_least_size{100};

// The game's shadow map of the whole level, copied round the camera at the game's pass over the scene with it
// (sun_map.hpp): the sun's shade from what our scene has not seen. The capture toggle sun_map: 1 as the game counts it,
// from where its cascades end; 0 none; 2, for tests, at every distance. Then the frames it was copied in, how often
// the whole of it, why it was not, and from where it counts (cm) and over what way.
inline std::atomic<bool> g_level_shadow_ready{false};
inline std::atomic<int> g_level_shadow{1};
inline std::atomic<bool> g_show_level_shadow{false};  // a test (sun_map 3): the sun's pass shows that map's shade alone
inline std::atomic<uint64_t> g_level_shadow_ran_at{0}, g_level_shadow_copies{0}, g_level_shadow_whole{0},
    g_level_shadow_skipped{0};
inline std::atomic<float> g_level_shadow_from{0}, g_level_shadow_over{0};
inline std::mutex g_level_shadow_mutex;
inline std::string g_level_shadow_why;
inline float g_level_shadow_along[3] = {};  // the way its light goes
// The sky's buffer while that map is in it (COMMON between our passes); null: none lately.
inline ID3D12Resource* LevelShadowMap() {
  return g_level_shadow_ready.load(std::memory_order_relaxed) && g_level_shadow.load(std::memory_order_relaxed) != 0 &&
                 OursRanLately(g_level_shadow_ran_at)
             ? ff7rt::gi::LevelBuffer()
             : nullptr;
}

// Ray-traced water reflections (water.hpp, water_patch.hpp).
inline std::atomic<bool> g_water_ready{false};
inline std::atomic<uint32_t> g_known_water{0}, g_water_clones{0}, g_water_refused{0};
inline std::atomic<uint64_t> g_water_early_binds{0}, g_water_draws{0}, g_water_passes{0}, g_water_skipped{0};
inline std::mutex g_water_mutex;
inline std::string g_water_why, g_water_skip_why;
inline ff7rt::gi::LightInputs g_water_last_in;
inline uint64_t g_water_present = 0;

// DLSS Ray Reconstruction's subsurface guide (sss_guide.hpp), made right after the game's subsurface recombine draw
// while NPC Motion's Ray Reconstruction asks for it (FF7RT_SubsurfaceGuide, addon.cpp: g_sss_asked_at is the count
// of recombine draws at its last call; the pass runs for the kSssAskedDraws draws after one, so nothing is made
// for a frame nobody reads). The capture toggle sss_guide (tests) switches it: off, none is given.
inline std::atomic<bool> g_sss_ready{false};
inline std::atomic<bool> g_sss_guide{true};
inline std::atomic<uint32_t> g_known_subsurface{0};
inline std::atomic<uint64_t> g_sss_draws{0}, g_sss_passes{0}, g_sss_skipped{0};
inline std::atomic<uint64_t> g_sss_asked_at{~uint64_t{0}};
constexpr uint64_t kSssAskedDraws = 8;
// Ray Reconstruction's guide for the game's blurs before it (blur_guide.hpp): what they start from is kept while NPC
// Motion asks for the guide at each evaluation (FF7RT_BlurGuide). The capture toggle blur_guide (tests) switches it.
inline std::atomic<bool> g_blur_ready{false};
inline std::atomic<bool> g_blur_guide{true};
inline std::atomic<uint32_t> g_known_blurs[2];  // the depth of field's and the motion blur's pipelines
inline std::atomic<uint64_t> g_blurs_kept[2], g_blur_guides{0}, g_blur_skipped{0};
// The game's motion blur after Ray Reconstruction instead of before it (motion_blur.hpp): kept at the game's draw, made
// again where NPC Motion asks (FF7RT_BeforeMotionBlur, FF7RT_MotionBlur). The capture toggle blur_after (tests)
// switches it.
inline std::atomic<bool> g_motion_blur_ready{false};
inline std::atomic<bool> g_blur_after{true};
inline std::atomic<uint64_t> g_motion_blurs{0};
inline std::mutex g_sss_mutex;
inline std::string g_sss_skip_why, g_blur_skip_why;

// In addon_pipelines.cpp.
void OnInitPipelineLayout(device* dev, uint32_t count, const pipeline_layout_param* params, pipeline_layout layout);
void OnDestroyPipelineLayout(device* dev, pipeline_layout layout);
void InitWaterPipelines(device* dev);
void ShutdownWaterPipelines(device* dev);
void OnInitPipeline(device* dev, pipeline_layout layout, uint32_t count, const pipeline_subobject* subobjects,
                    pipeline pipeline);
void OnDestroyPipeline(device* dev, pipeline pipeline);

// In addon_lists.cpp.
void OnInitCommandList(command_list* cmd_list);
void OnDestroyCommandList(command_list* cmd_list);
void OnResetCommandList(command_list* cmd_list);
void OnBindRenderTargetsAndDepthStencil(command_list* cmd_list, uint32_t count, const resource_view* rtvs,
                                        resource_view dsv);
void OnBindPipelineStates(command_list* cmd_list, uint32_t count, const dynamic_state* states, const uint32_t* values);
void OnBindViewports(command_list* cmd_list, uint32_t first, uint32_t count, const viewport* viewports);
void OnBindScissorRects(command_list* cmd_list, uint32_t first, uint32_t count, const rect* rects);
void OnBindVertexBuffers(command_list* cmd_list, uint32_t first, uint32_t count, const resource* buffers,
                         const uint64_t* offsets, const uint32_t* strides);
void OnBindIndexBuffer(command_list* cmd_list, resource buffer, uint64_t offset, uint32_t index_size);
bool OnBeginRenderPass(command_list* cmd_list, uint32_t count, const render_pass_render_target_desc* rts,
                       const render_pass_depth_stencil_desc* ds, render_pass_flags);
bool OnEndRenderPass(command_list* cmd_list);
void OnBarrier(command_list* cmd_list, uint32_t count, const resource* resources, const resource_usage*,
               const resource_usage* new_states);
void OnBindPipeline(command_list* cmd_list, pipeline_stage stages, pipeline pipeline);
void OnBindDescriptorTables(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t first,
                            uint32_t count, const descriptor_table* tables, uint32_t, const uint32_t*);
void OnPushDescriptors(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                       const descriptor_table_update& update);
void OnPushConstants(command_list* cmd_list, shader_stage stages, pipeline_layout layout, uint32_t param,
                     uint32_t first, uint32_t count, const void* values);
D3D12_GPU_VIRTUAL_ADDRESS Address(const buffer_range& range);
bool CanRestore(const ff7r::Layouts& layouts, const Bound& bound, std::string* why, const char* stage = "compute");
bool CanRestoreSet(const Bound& bound, std::string* why);
void RestoreCompute(ID3D12GraphicsCommandList* list, const Bound& bound);
void RestoreGraphics(ID3D12GraphicsCommandList* list, const Bound& bound, ID3D12RootSignature* override_root = nullptr);
ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle);
ID3D12DescriptorHeap* HeapOfCached(device* dev, CommandListData& data, uint64_t gpu_handle);
bool MakeBindings(device* dev, const ff7r::Layouts& layouts, const Bound& bound, ff7rt::PassKind kind,
                  shader_stage stage, ff7rt::survey::GameBindings* game, ID3D12DescriptorHeap** heap, std::string* why,
                  uint32_t groups_register = 2);

// In addon_passes_env.cpp / addon_passes_draws.cpp.
void HookExecuteIndirect(ID3D12GraphicsCommandList* native);  // (the class's: once for all lists)
void UnhookExecuteIndirect();
bool OnDispatch(command_list* cmd_list, uint32_t x, uint32_t y, uint32_t z);
bool OnDispatchMesh(command_list* cmd_list, uint32_t, uint32_t, uint32_t);
bool OnDrawOrDispatchIndirect(command_list* cmd_list, indirect_command type, resource, uint64_t, uint32_t, uint32_t);
bool OnDraw(command_list* cmd_list, uint32_t, uint32_t, uint32_t, uint32_t);
bool OnDrawIndexed(command_list* cmd_list, uint32_t index_count, uint32_t instance_count, uint32_t first_index,
                   int32_t vertex_offset, uint32_t first_instance);
void OnCloseCommandList(command_list* cmd_list);
void OnExecuteCommandList(command_queue* queue, command_list* cmd_list);

}  // namespace ff7rt::addon
