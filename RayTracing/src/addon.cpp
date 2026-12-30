// FF7 Rebirth Ray Tracing (docs/plan.md, "Stage 2 in game", "Stage 3"): ray-traced sun shadows and ambient occlusion
// in the game's picture, on top of stage 1's capture of the scene (capture_manager.hpp). Every frame the characters and
// props are kept and refit at their lists' closes; at the first light draw of a view that needs it the view's scene is
// built (the environment's instances, the characters' and props', the TLAS). Our passes (screen_pass.hpp) write into
// the game's textures before its draws read them: at the AO texture's first reader after the game's AO resolve (Kalm:
// the first local light) our AO into it, which the lights and the ambient composite read; at the sun's draw (the
// directional light's deferred pixel shader over the screen) our visibility into the light attenuation texture's .x
// and .y; then the game's state is put back. SunShadowsKey (Delete, M4 on the user's keyboard) and RtAoKey (Insert, M1)
// switch between ours and the game's. Stage 5's ambient light (Gi in the ini; docs/plan.md, "Step 1 in game"): the
// game's ambient composite patched into a clone of its pipeline, bound in its place while ours is on, and our pass at
// SampleGI's dispatch writing EnvironmentIrradianceB for it; GiKey (F2) switches it. Frames and views are told by the
// View's contents, not by presents (with frame generation ReShade's present comes for every shown frame), and of the
// presents only those count that show a new frame of the game's (frame_clock.hpp).
// Once every LogSeconds the log: what ran, the capture's state, our GPU and CPU time, and the depth check against the
// view's scene.
// This file: the add-on's registration and settings, the device, the present and the log. The others are
// addon_pipelines.cpp, addon_lists.cpp and addon_passes.cpp; addon_state.hpp holds what they share.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <cmath>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <thread>
#include <type_traits>

// Before reshade.hpp (addon_state.hpp): register_addon then takes ReShade's Dear ImGui function table, which the
// on-screen label (addon_overlay.cpp) draws with.
#define ImTextureID ImU64
#include <imgui.h>

#include "addon_state.hpp"
#include "blur_guide.hpp"
#include "build_info.h"
#include "common/adapter.hpp"
#include "common/addon.hpp"
#include "common/links.hpp"
#include "frame_clock.hpp"
#include "frame_spikes.hpp"
#include "gpu_crash.hpp"
#include "motion_blur.hpp"
#include "scene_fit.hpp"
#include "shown_sky.hpp"
#include "sss_guide.hpp"

namespace ff7rt::addon {

namespace {

using ff7r::KeyPressed;

std::string g_reflection_error;

double g_log_seconds = 10.0;

bool g_capture_enabled = true;

ff7rt::capture::Settings g_settings;

fs::path g_dump_folder;  // DumpFolder: the check's distances are written there (empty: not)

// Files written off the present thread (session 37: a check image's fwrite on it waited 19 s behind another program's
// disk writes and the game froze): the present hands a file's bytes over, this thread writes them in order and logs
// each. A stalled disk drops what does not fit in the queue rather than wait. Stopped with the device (its queue
// written), never under the loader lock.
class FileWriter {
 public:
  void Write(fs::path file, std::vector<uint8_t> bytes) {
    {
      std::lock_guard lock(mutex_);
      if (stopping_) return;
      if (queue_.size() >= kMostQueued) {
        ++dropped_;
        return;
      }
      queue_.push_back({std::move(file), std::move(bytes)});
      if (!thread_.joinable()) thread_ = std::thread([this] { Run(); });
    }
    wake_.notify_one();
  }

  void Stop() {
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    queue_.clear();
    stopping_ = false;
  }

  // At the process's end: Windows has ended every other thread before the add-on is told, this one among them, and
  // nothing ran Stop, as the game exits without destroying its device. The std::thread must not reach its destructor
  // still attached: that is std::terminate, and every exit of a session that had written a check image was recorded
  // as the game crashing inside our add-on (0xc0000409 in abort, 2026-12-04 to 2026-12-09). No lock is taken: the
  // thread may have been ended while it held one.
  void Abandon() {
    if (thread_.joinable()) thread_.detach();
  }

  uint64_t dropped() {
    std::lock_guard lock(mutex_);
    return dropped_;
  }

 private:
  struct Job {
    fs::path file;
    std::vector<uint8_t> bytes;
  };
  static constexpr size_t kMostQueued = 8;

  void Run() {
    for (;;) {
      Job job;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [&] { return stopping_ || !queue_.empty(); });
        if (queue_.empty()) return;  // stopping, and everything written
        job = std::move(queue_.front());
        queue_.pop_front();
      }
      std::error_code ec;
      fs::create_directories(job.file.parent_path(), ec);
      FILE* f = nullptr;
      if (_wfopen_s(&f, job.file.c_str(), L"wb") == 0 && f != nullptr) {
        const size_t written = fwrite(job.bytes.data(), 1, job.bytes.size(), f);
        fclose(f);
        g_part.Log(written == job.bytes.size() ? reshade::log::level::info : reshade::log::level::warning,
                   std::string(job.file.extension() == L".muv"     ? "Transfer trace "
                               : job.file.extension() == L".lamps" ? "Lamps "
                                                                   : "Check image ") +
                       (written == job.bytes.size() ? "written: " : "cut short: ") + job.file.string());
      }
    }
  }

  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Job> queue_;
  bool stopping_ = false;
  uint64_t dropped_ = 0;
};

FileWriter g_file_writer;

// Build 3 (8): GpuCrashReport, where the GPU was when the game lost it (gpu_crash.hpp): 1 by our own steps' markers, 2
// by DRED, turned on before the game's device, at every operation.
int g_gpu_crash_report = 0;
std::string g_gpu_crash_state;                   // for the device line: on, or why not
ff7rt::gpu_crash::Watcher* g_watcher = nullptr;  // never destroyed under the loader lock: stopped with the device

// The sky's lowest and highest colour (nits, per channel) over a log window, read at every present: how steady it is
// while the camera turns (build 2's check).
struct SkyRange {
  float low[3] = {}, high[3] = {};
  bool any = false;
  void Add(const float rgb[3]) {
    for (int c = 0; c < 3; ++c) {
      low[c] = any ? std::min(low[c], rgb[c]) : rgb[c];
      high[c] = any ? std::max(high[c], rgb[c]) : rgb[c];
    }
    any = true;
  }
};

// Keep Ray Reconstruction's subsurface guide available with lighting off. Only
// geometry, acceleration structures and the light passes need a scene.
bool SceneNeeded() {
  return SunOn() || LocalOn() || AoOn() || NeedsProbes();
}
void SceneOnForOursImpl() {
  g_manager.SetSceneOn(SceneNeeded());
  g_manager.SetWantNonCasterProps(NeedsProbes() && g_emissive_reflections.load(std::memory_order_relaxed));
}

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
void ApplyProfile() {
  const auto p = g_requested.load();
  const auto before = g_active.exchange(p);
  if (before == p) return;
  // A preset changes sample counts, not bindings. Keep our direct light armed across
  // Performance/Quality switches to avoid one frame of game lamps.
  if (!before.enabled || !p.enabled || before.mode != p.mode) g_direct_view.store({});
  SceneOnForOursImpl();
  g_part.Log(reshade::log::level::info, "Lighting: " + LightingDescription(p) + ".");
}

// A setting's text as UTF-8 (the capture sequence).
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

const char* ColorSpaceName(color_space cs) {
  switch (cs) {
    case color_space::srgb:
      return "srgb";
    case color_space::scrgb:
      return "scrgb";
    case color_space::hdr10_pq:
      return "hdr10_pq";
    case color_space::hdr10_hlg:
      return "hdr10_hlg";
    default:
      return "unknown";
  }
}

// The capture step toggle cut=N (g_test_cut, g_test_cut_in): a camera cut on demand, now.
void TestCut() {
  g_test_cut = true;
  g_test_cut_ambient = true;
  auto& link = ff7r::links::TestCut();
  const bool reset = link.Find() == ff7r::links::Found::kYes;
  if (reset) link.fn();
  g_part.Log(reshade::log::level::info,
             reset ? "A camera cut on demand (the capture toggle cut): the lamps' history and Ray Reconstruction's "
                     "start anew."
                   : "A camera cut on demand (the capture toggle cut): the lamps' history starts anew (no NPC Motion "
                     "to restart Ray Reconstruction's).");
}

// The game's camera cuts as NPC Motion counts them (a film's times and its cuts=N), empty without it.
std::function<uint64_t()> CaptureCuts() {
  auto& cuts = ff7r::links::CameraCuts();
  if (cuts.Find() != ff7r::links::Found::kYes) return {};
  return [fn = cuts.fn] { return static_cast<uint64_t>(fn()); };
}

// With a CaptureKey, a line for each camera cut the game's own DLSS makes, for the tools that find a flight's shots in
// the log (tools/check_cabin.py, CUT). Ray Reconstruction writes its own.
void LogCutsWithoutRayReconstruction() {
  static uint64_t seen = 0, runs_seen = 0;
  auto& cuts = ff7r::links::CameraCuts();
  if (g_capture_key == 0 || cuts.Find() != ff7r::links::Found::kYes) return;
  auto& runs = ff7r::links::RayReconstructionRuns();
  const uint64_t count = cuts.fn();
  unsigned long long evaluations = 0;
  bool wanted = false;
  const uint64_t ran = runs.Find() == ff7r::links::Found::kYes ? runs.fn(&evaluations, &wanted) : 0;
  if (count != seen && ran == runs_seen)
    g_part.Log(reshade::log::level::info, "DLSS Super Resolution: a camera cut; number " + std::to_string(count) + ".");
  seen = count;
  runs_seen = ran;
}

bool CaptureGetToggle(const std::string& name, int* out) {
  const auto p = g_requested.load();
  if (name == "lighting" || name == "enabled") {
    *out = p.enabled ? 1 : 0;
  } else if (name == "quality_mask") {
    *out = p.quality;
  } else if (name == "capture_test") {
    *out = g_capture_test.load(std::memory_order_relaxed);
  } else if (name == "sun") {
    *out = p.Checked(lighting::kSun) ? 1 : 0;
  } else if (name == "local") {
    *out = p.Checked(lighting::kLocal) ? 1 : 0;
  } else if (name == "faces") {
    *out = g_face_shadows.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "local_unsh") {
    *out = g_local_unshadowed.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "hair_lets") {
    *out = static_cast<int>(g_hair_lets.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "hair_start") {
    *out = static_cast<int>(g_hair_bias.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "hair_pairs") {
    *out = g_hair_pairs.load(std::memory_order_relaxed);
  } else if (name == "sun_scaled") {
    *out = g_sun_scaled.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "ray_lift") {
    *out = g_ray_lifts.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "sizes") {
    *out = g_least_size.load(std::memory_order_relaxed);
  } else if (name == "sun_map") {
    *out = g_show_level_shadow.load(std::memory_order_relaxed) ? 3 : g_level_shadow.load(std::memory_order_relaxed);
  } else if (name == "local_soft") {
    *out = g_local_soft_override.load(std::memory_order_relaxed);
  } else if (name == "ao") {
    *out = p.Checked(lighting::kAo) ? 1 : 0;
  } else if (name == "ao_cm") {
    *out = static_cast<int>(g_ao_radius.load(std::memory_order_relaxed) + 0.5f);
  } else if (name == "ao_percent") {
    *out = static_cast<int>(g_ao_strength.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "bounced") {
    *out = static_cast<int>(g_bounced_light.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "day") {
    *out = g_day.load(std::memory_order_relaxed);
  } else if (name == "eye") {
    *out = g_eye.load(std::memory_order_relaxed);
  } else if (name == "eye_lamps") {
    *out = g_eye_lamps.load(std::memory_order_relaxed);
  } else if (name == "sky_clouds") {
    *out = g_sky_clouds.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "lamp_times") {
    *out = g_lamp_times.load(std::memory_order_relaxed);
  } else if (name == "lamp_most") {
    *out = g_lamp_most.load(std::memory_order_relaxed);
  } else if (name == "lamp_nit") {
    *out = g_lamp_nit.load(std::memory_order_relaxed);
  } else if (name == "lamp_gleam") {
    *out = g_lamp_gleam.load(std::memory_order_relaxed);
  } else if (name == "found_times") {
    *out = g_found_times.load(std::memory_order_relaxed);
  } else if (name == "found_copies") {
    *out = g_found_copies.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "fire_times") {
    *out = g_fire_times.load(std::memory_order_relaxed);
  } else if (name == "candle_share") {
    *out = g_candle_share.load(std::memory_order_relaxed);
  } else if (name == "mist") {
    *out = g_mist.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "gi") {
    *out = p.Checked(lighting::kGi) ? 1 : 0;
  } else if (name == "reflections") {
    *out = p.Checked(lighting::kReflections) ? 1 : 0;
  } else if (name == "rr_form") {
    *out = g_rr_form.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_character") {
    *out = g_rr_character_on.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "contact") {
    *out = static_cast<int>(g_rr_contact.load(std::memory_order_relaxed));
  } else if (name == "detail") {
    *out = g_rr_detail.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "detail_view") {
    *out = g_rr_detail_view.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_hits") {
    *out = static_cast<int>(g_rr_hits.load(std::memory_order_relaxed));
  } else if (name == "bounce_test") {
    *out = static_cast<int>(g_bounce_test.load(std::memory_order_relaxed));
  } else if (name == "path_rays") {
    *out = static_cast<int>(g_path_rays.load(std::memory_order_relaxed));
  } else if (name == "pairs") {
    *out = static_cast<int>(g_scenery_pairs.load(std::memory_order_relaxed));
  } else if (name == "rr_fresh") {
    *out = g_rr_fresh.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "bounce") {
    *out = g_bounce_cache.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "chr_hits") {
    *out = static_cast<int>(g_rr_character_hits.load(std::memory_order_relaxed));
  } else if (name == "props_env") {
    *out = g_props_as_environment.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "albedo_off") {
    *out = g_albedo_off.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "glossy_form") {
    *out = g_rr_glossy_form.load(std::memory_order_relaxed);
  } else if (name == "skip_ssr") {
    *out = g_skip_ssr.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_ao") {
    *out = g_skip_ao.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_sunproj") {
    *out = g_skip_sun_projection.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_shadows") {
    *out = static_cast<int>(g_skip_shadows.load(std::memory_order_relaxed));
  } else if (name == "detail_rays") {
    *out = static_cast<int>(g_rr_detail_rays.load(std::memory_order_relaxed));
  } else if (name == "rough_one_hit") {
    *out = g_rr_rough_one_hit.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "ao_rays") {
    *out = static_cast<int>(g_rr_ao_rays.load(std::memory_order_relaxed));
  } else if (name == "emissive") {
    *out = g_emissive_reflections.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "emissive_k") {
    *out = static_cast<int>(g_emissive_k.load(std::memory_order_relaxed));
  } else if (name == "rr_diag") {
    *out = static_cast<int>(g_rr_diag.load(std::memory_order_relaxed));
  } else if (name == "diag_pass") {
    *out = static_cast<int>(g_rr_diag_pass.load(std::memory_order_relaxed));
  } else if (name == "hair_kind") {
    *out = g_rr_hair_kind.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_white") {
    *out = g_rr_white.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_far") {
    *out = static_cast<int>(g_rr_far_lookups.load(std::memory_order_relaxed));
  } else if (name == "open_tests") {
    *out = static_cast<int>(g_rr_open_tests.load(std::memory_order_relaxed));
  } else if (name == "quality") {
    *out = static_cast<int>(g_ambient_quality.load(std::memory_order_relaxed));
  } else if (name == "path_traced") {
    *out = p.Path() ? 1 : 0;
  } else if (name == "path_indirect") {
    *out = g_path_indirect.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "pt_debug") {
    *out = static_cast<int>(g_pt_debug.load(std::memory_order_relaxed));
  } else if (name == "blockers") {
    *out = static_cast<int>(g_show_blockers.load(std::memory_order_relaxed));
  } else if (name == "skin_rays") {
    *out = ff7rt::probes::SubsurfaceRaysSet();
  } else if (name == "sss_guide") {
    *out = g_sss_guide.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "blur_guide") {
    *out = g_blur_guide.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "blur_after") {
    *out = g_blur_after.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "cut") {
    *out = 0;  // one frame's: nothing to put back
  } else {
    return false;
  }
  return true;
}

bool CaptureSetToggle(const std::string& name, int value) {
  auto p = g_requested.load();
  if (name == "lighting" || name == "enabled") {
    p.enabled = value != 0;
  } else if (name == "quality_mask") {
    p.quality = static_cast<uint8_t>(value & 63);
  } else if (name == "capture_test") {
    g_capture_test = static_cast<uint32_t>(value) & 0xffffu;
  } else if (name == "sun") {
    p.Check(lighting::kSun, value != 0);
  } else if (name == "local") {
    p.Check(lighting::kLocal, value != 0);
  } else if (name == "faces") {
    g_face_shadows = value != 0;
    g_manager.SetNonCasterSkinnedCast(value != 0);
  } else if (name == "local_unsh") {
    g_local_unshadowed = value != 0;
  } else if (name == "hair_lets") {
    g_hair_lets = std::clamp(value, 0, 100) * 0.01f;
  } else if (name == "hair_start") {
    g_hair_bias = std::clamp(value * 0.01f, 0.0f, ff7rt::kHairMost);
  } else if (name == "hair_pairs") {
    g_hair_pairs = std::clamp(value, -1, 2);
  } else if (name == "sun_scaled") {
    g_sun_scaled = value != 0;
  } else if (name == "ray_lift") {
    g_ray_lifts = value != 0;
  } else if (name == "sizes") {
    g_least_size = std::clamp(value, 0, 10000);
    g_manager.SetLeastSize(static_cast<uint32_t>(g_least_size.load(std::memory_order_relaxed)));
  } else if (name == "sun_map") {
    g_level_shadow = std::clamp(value, 0, 2);
    g_show_level_shadow = value == 3;
  } else if (name == "local_soft") {
    g_local_soft_override = std::clamp(value, -1, 1);
  } else if (name == "ao") {
    p.Check(lighting::kAo, value != 0);
  } else if (name == "ao_cm") {
    g_ao_radius = static_cast<float>(std::clamp(value, 10, 5000));
  } else if (name == "ao_percent") {
    g_ao_strength = std::clamp(value, 0, 100) * 0.01f;
  } else if (name == "bounced") {
    g_bounced_light = std::clamp(value * 0.01f, kLeastBounced, kMostBounced);
  } else if (name == "day") {
    g_day = std::clamp(value, -1, 3);
  } else if (name == "eye") {
    g_eye = std::clamp(value, -1, 10000);
  } else if (name == "eye_lamps") {
    g_eye_lamps = std::clamp(value, -1, 100);
  } else if (name == "sky_clouds") {
    g_sky_clouds = value != 0;
  } else if (name == "lamp_times") {
    g_lamp_times = std::clamp(value, -1, 100000);
  } else if (name == "lamp_most") {
    g_lamp_most = std::clamp(value, -1, 1000000);
  } else if (name == "lamp_nit") {
    g_lamp_nit = std::clamp(value, -1, 100000);
  } else if (name == "lamp_gleam") {
    g_lamp_gleam = std::clamp(value, -1, 1000);
  } else if (name == "found_times") {
    g_found_times = std::clamp(value, -1, 100000);
  } else if (name == "found_copies") {
    g_found_copies = value != 0;
  } else if (name == "fire_times") {
    g_fire_times = std::clamp(value, -1, 100000);
  } else if (name == "candle_share") {
    g_candle_share = std::clamp(value, -1, 1000);
  } else if (name == "mist") {
    g_mist = value != 0;
  } else if (name == "gi") {
    p.Check(lighting::kGi, value != 0);
  } else if (name == "reflections") {
    p.Check(lighting::kReflections, value != 0);
  } else if (name == "rr_form") {
    g_rr_form = value != 0;
  } else if (name == "rr_character") {
    g_rr_character_on = value != 0;
  } else if (name == "contact") {
    g_rr_contact = static_cast<uint32_t>(value) & 3u;
  } else if (name == "detail") {
    g_rr_detail = value != 0;
  } else if (name == "detail_view") {
    g_rr_detail_view = value != 0;
  } else if (name == "rr_hits") {
    g_rr_hits = static_cast<uint32_t>(std::clamp(value, 1, 2));
  } else if (name == "bounce_test") {
    g_bounce_test = static_cast<uint32_t>(value) & kBounceTestBits;  // probes::SetBounceTest's, kKeepLastShot
  } else if (name == "path_rays") {
    g_path_rays = static_cast<uint32_t>(std::clamp(value, 0, 8));
  } else if (name == "pairs") {
    g_scenery_pairs = static_cast<uint32_t>(std::clamp(value, 0, 2));
  } else if (name == "rr_fresh") {
    g_rr_fresh = value != 0;
  } else if (name == "bounce") {
    g_bounce_cache = value != 0;
  } else if (name == "chr_hits") {
    g_rr_character_hits = static_cast<uint32_t>(std::clamp(value, 1, 2));
  } else if (name == "props_env") {
    g_props_as_environment = value != 0;
  } else if (name == "albedo_off") {
    g_albedo_off = value != 0;
  } else if (name == "glossy_form") {
    g_rr_glossy_form = std::clamp(value, 0, 3);
  } else if (name == "path_traced") {
    p.mode = value ? lighting::Mode::kPath : lighting::Mode::kRay;
  } else if (name == "path_indirect") {
    g_path_indirect = value != 0;
  } else if (name == "pt_debug") {
    g_pt_debug = static_cast<uint32_t>(std::clamp(value, 0, 268435455));
  } else if (name == "blockers") {
    g_show_blockers = static_cast<uint32_t>(std::clamp(value, 0, 3));
  } else if (name == "skin_rays") {
    ff7rt::probes::SetSubsurfaceRays(value);
  } else if (name == "sss_guide") {
    g_sss_guide = value != 0;
  } else if (name == "blur_guide") {
    g_blur_guide = value != 0;
  } else if (name == "blur_after") {
    g_blur_after = value != 0;
  } else if (name == "cut") {
    if (value > 0) g_test_cut_in = value;
  } else if (name == "skip_ssr") {
    g_skip_ssr = value != 0;
  } else if (name == "skip_ao") {
    g_skip_ao = value != 0;
  } else if (name == "skip_sunproj") {
    g_skip_sun_projection = value != 0;
  } else if (name == "skip_shadows") {
    g_skip_shadows = static_cast<uint32_t>(std::clamp(value, 0, 3));
  } else if (name == "detail_rays") {
    g_rr_detail_rays = static_cast<uint32_t>(std::clamp(value, 0, 15));
  } else if (name == "rough_one_hit") {
    g_rr_rough_one_hit = value != 0;
  } else if (name == "ao_rays") {
    g_rr_ao_rays = static_cast<uint32_t>(std::clamp(value, 0, 16));
  } else if (name == "emissive") {
    g_emissive_reflections = value != 0;
    SceneOnForOurs();
  } else if (name == "emissive_k") {
    g_emissive_k = static_cast<uint32_t>(std::clamp(value, 0, 255));
  } else if (name == "rr_diag") {
    g_rr_diag = static_cast<uint32_t>(std::clamp(value, 0, 63));
  } else if (name == "diag_pass") {
    g_rr_diag_pass = static_cast<uint32_t>(std::clamp(value, 0, 2));
  } else if (name == "hair_kind") {
    g_rr_hair_kind = value != 0;
  } else if (name == "rr_white") {
    g_rr_white = value != 0;
  } else if (name == "rr_far") {
    g_rr_far_lookups = static_cast<uint32_t>(std::clamp(value, 0, 60) / 4 * 4);
  } else if (name == "open_tests") {
    g_rr_open_tests = static_cast<uint32_t>(std::clamp(value, 0, 60) / 4 * 4);
  } else if (name == "quality") {
    g_ambient_quality = static_cast<uint32_t>(std::clamp(value, 0, static_cast<int>(kQualities)));
  } else {
    return false;
  }
  g_requested = p;
  return true;
}

double Frequency() {
  LARGE_INTEGER value;
  QueryPerformanceFrequency(&value);
  return static_cast<double>(value.QuadPart);
}

IDXGIAdapter3* g_adapter = nullptr;

// Before the game makes a device: DRED on, once (its settings hold for the devices made after).
bool OnCreateDevice(device_api api, uint32_t&) {
  if (api != device_api::d3d12 || g_gpu_crash_report != 2 || !g_gpu_crash_state.empty()) return false;
  std::string error;
  g_gpu_crash_state = ff7rt::gpu_crash::EnableDred(&error) ? "at every operation" : "not available (" + error + ")";
  return false;
}

// A GPU crash report: to the log, and to the DumpFolder when there is one.
void WriteCrashReport(const std::string& dred) {
  const std::string report = dred + g_manager.DecodeCheckpoints();
  g_part.Log(reshade::log::level::error, report);
  ff7r::Background().Flush();  // in the log before the process may end (the game exits on a removed device)
  if (g_dump_folder.empty()) return;
  std::error_code ec;
  fs::create_directories(g_dump_folder, ec);
  SYSTEMTIME t;
  GetLocalTime(&t);
  char name[64];
  snprintf(name, sizeof(name), "gpu_crash_%04u%02u%02u_%02u%02u%02u.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
           t.wSecond);
  std::ofstream(g_dump_folder / name) << report << "\n";
}

// Ours start (StartOurs) where Ray Reconstruction first runs, on a thread of their own (BeginStart): the device they
// start on, kept from its start to its end, and the device they started on (each under g_start_mutex, which a start
// holds, so that the device's end waits for a start under way).
std::mutex g_start_mutex;
ID3D12Device* g_start_device = nullptr;
ID3D12Device* g_ours_device = nullptr;
enum StartState : int { kStartNone, kStarting, kStarted };
std::atomic<int> g_start_state{kStartNone};
void StartOurs(ID3D12Device* native, std::string& text);

// The device's facts at its start; ours with it only where they need no Ray Reconstruction
// (RequireRayReconstruction=0), else at its first evaluation (BeginStart).
void OnInitDevice(device* dev) {
  if (dev->get_api() != device_api::d3d12) return;
  InitWaterPipelines(dev);
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  std::string text;
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    text += "ray tracing tier " + std::to_string(options5.RaytracingTier / 10) + "." +
            std::to_string(options5.RaytracingTier % 10);
  g_srv_increment = native->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  if (g_adapter == nullptr) g_adapter = ff7r::AdapterOf(native).Detach();
  if (!g_require_rr) {
    StartOurs(native, text);
    g_start_state = kStarted;
    g_ours_live = true;
  } else {
    std::lock_guard lock(g_start_mutex);
    g_start_device = native;
    text += "; ours start at Ray Reconstruction's first evaluation";
  }
  g_part.Log(reshade::log::level::info, "Device: " + text + ".");
}

// The scene's memory where the INI leaves it to us, by the card's own.
void SizeScene() {
  const uint64_t card_mb = ff7r::CardMemoryMb(g_adapter);
  const auto fits = card_mb != 0 ? ff7rt::capture::SceneMemoryFor(card_mb) : ff7rt::capture::SceneMemory{};
  if (g_settings.soup_mb == 0) g_settings.soup_mb = fits.soup_mb;
  if (g_settings.blas_mb == 0) g_settings.blas_mb = fits.blas_mb;
  g_settings.soup_mb = std::max(g_settings.soup_mb, 16u);
  g_settings.blas_mb = std::max(g_settings.blas_mb, 16u);
}

// Ours: the capture and its GPU crash watch, our passes' resources, the subsurface guide. `text` gets what started
// and what did not, for the log.
void StartOurs(ID3D12Device* native, std::string& text) {
  g_ours_device = native;
  if (g_capture_enabled && !g_manager_ready) {
    std::string error;
    SizeScene();
    if (g_manager.Initialize(native, g_settings, &error)) {
      g_manager_ready = true;
      SceneOnForOurs();
      if (g_settings.frame_scene) {
        g_manager.SetWantNonCasterSkinned(true);  // build 42: every face in the scene (session 76)
        g_manager.SetNonCasterSkinnedCast(g_face_shadows.load(std::memory_order_relaxed));  // build 43
        std::string pass_error;
        std::lock_guard lock(g_screen_mutex);
        if (g_screen_pass.Initialize(native, &pass_error)) g_screen_ready = true;
        else text += "; our sun and AO passes not available: " + pass_error;
      }
      if (g_gpu_crash_report == 1) {
        std::string marks_error;
        g_gpu_crash_state = ff7rt::gpu_crash::EnableMarkers(native, &marks_error)
                                ? "at our steps"
                                : "not available (" + marks_error + ")";
      }
      if (!g_gpu_crash_state.empty() && g_watcher == nullptr) {
        std::string watch_error;
        g_watcher = new ff7rt::gpu_crash::Watcher;
        if (!g_watcher->Start(
                native, [](D3D12_GPU_VIRTUAL_ADDRESS va) { return g_manager.DescribeAddress(va); }, WriteCrashReport,
                &watch_error))
          g_gpu_crash_state += ", but no watch (" + watch_error + ")";
      }
      if (!g_gpu_crash_state.empty()) text += "; GPU crash report " + g_gpu_crash_state;
      text += "; capture ready (copies " + std::to_string(g_settings.copies_mb) + " MB, soup " +
              std::to_string(g_settings.soup_mb) + " MB and its UVs " + std::to_string(g_settings.soup_mb / 3) +
              " MB, BLASes " + std::to_string(g_settings.blas_mb) + " MB, albedo tiles " +
              std::to_string(g_settings.albedo_tiles) + ", section albedo slots " +
              std::to_string(g_settings.albedo_sections) + ")";
    } else {
      text += "; capture not available: " + error;
    }
  }
  if (!g_gi_ready) {
    std::string gi_error;
    if (ff7rt::gi::Initialize(native, &gi_error)) {
      g_gi_ready = true;
      if (std::string mist_error; !ff7rt::mist::Initialize(native, &mist_error))
        text += "; no mist in our mirrors: " + mist_error;
      std::string map_error;
      g_level_shadow_ready = ff7rt::sun_map::Initialize(native, &map_error);
      if (!g_level_shadow_ready) text += "; no shade from what has not been seen: " + map_error;
    } else {
      text += "; the ambient light's pass not available: " + gi_error;
    }
  }
  if (!g_probes_ready) {
    std::string probes_error;
    if (ff7rt::probes::Initialize(native, ff7rt::probes::UpdatedCount(g_probe_settings), g_probe_settings.rays,
                                  &probes_error)) {
      g_probes_ready = true;
      if (!g_scan_ready) {
        std::string scan_error;
        if (ff7rt::lamp_scan::Initialize(native, &scan_error)) g_scan_ready = true;
        else text += "; no light from the lamps the game has none for: " + scan_error;
      }
      if (!g_water_ready) {
        std::string water_error;
        if (ff7rt::water::Initialize(native, &water_error)) g_water_ready = true;
        else text += "; water reflections not available: " + water_error;
      }
      switch (ff7rt::probes::LampsWhere()) {
        case ff7rt::probes::LampsMemory::kGpuUploadHeap:
          text += "; the lamps in video memory (a GPU upload heap)";
          break;
        case ff7rt::probes::LampsMemory::kCopied:
          text += g_lamps_memory == 1 ? "; the lamps copied into video memory (LampsMemory=1)"
                                      : "; the lamps copied into video memory (no GPU upload heap: Resizable BAR off "
                                        "or an older D3D12)";
          break;
        default:
          text +=
              "; the lamps in system memory (LampsMemory=2, or no video memory for their copies), slower where "
              "many are kept";
          break;
      }
    } else text += "; the probes not available: " + probes_error;
  }
  if (g_probes_ready) MakeAheadOfSampleGi(native, text);  // (on the probes' root signature)
  // Whether our scene fits the view (scene_fit.hpp): our sun, AO and ambient passes read its verdict on the GPU.
  if (g_manager_ready && !g_fit_ready) {
    std::string fit_error;
    if (ff7rt::scene_fit::Initialize(native, &fit_error)) g_fit_ready = true;
    else text += "; our scene's fit not judged, so none of our passes run: " + fit_error;
  }
  // Ray Reconstruction's subsurface guide (sss_guide.hpp), made while NPC Motion's Ray Reconstruction asks for it.
  if (!g_sss_ready) {
    std::string sss_error;
    if (ff7rt::sss_guide::Initialize(native, &sss_error)) g_sss_ready = true;
    else text += "; no subsurface guide for Ray Reconstruction: " + sss_error;
  }
  // And its guide for the game's blurs before it (blur_guide.hpp).
  if (!g_blur_ready) {
    std::string blur_error;
    if (ff7rt::blur_guide::Initialize(native, &blur_error)) g_blur_ready = true;
    else text += "; no blur guide for Ray Reconstruction: " + blur_error;
  }
  // And the game's motion blur made after it (motion_blur.hpp).
  if (!g_motion_blur_ready) {
    std::string blur_error;
    if (ff7rt::motion_blur::Initialize(native, &blur_error)) g_motion_blur_ready = true;
    else text += "; the motion blur stays before Ray Reconstruction: " + blur_error;
  }
}

// Ours start on a thread of their own (a second of the GPU's resources and pipelines made: no long frame of the
// game's), taken up at a present after it (FollowRayReconstruction).
void BeginStart() {
  int none = kStartNone;
  if (!g_start_state.compare_exchange_strong(none, kStarting)) return;
  std::thread([] {
    std::lock_guard lock(g_start_mutex);
    if (g_start_device == nullptr) {  // the device ended first
      g_start_state = kStartNone;
      return;
    }
    const uint64_t began = Now();
    std::string text;
    StartOurs(g_start_device, text);
    char took[96];
    snprintf(took, sizeof(took), "Started at Ray Reconstruction's first evaluation (%.0f ms, a thread of ours)",
             1e3 * static_cast<double>(Now() - began) / Frequency());
    g_part.Log(reshade::log::level::info, took + text + ".");
    g_start_state = kStarted;
  }).detach();
}

void OnDestroyDevice(device* dev) {
  ShutdownWaterPipelines(dev);
  g_frame_capture.Shutdown();
  {
    auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
    std::lock_guard lock(g_start_mutex);  // a start under way ends first
    if (g_start_device == native) g_start_device = nullptr;
    if (g_ours_device != native) {  // ours never started on it
      g_file_writer.Stop();
      return;
    }
    g_ours_device = nullptr;
  }
  g_ours_live = false;
  g_start_state = kStartNone;
  if (g_watcher != nullptr) {
    g_watcher->Stop();
    delete g_watcher;
    g_watcher = nullptr;
  }
  g_water_ready = false;
  ff7rt::water::Shutdown();
  {
    std::lock_guard lock(g_water_mutex);
    g_water_last_in = {};
    g_water_present = 0;
  }
  g_manager_ready = false;
  g_screen_ready = false;
  {
    std::lock_guard lock(g_screen_mutex);
    g_screen_pass.Shutdown();
    g_lamp_patterns = {};
  }
  g_manager.Shutdown();
  ff7rt::survey::Shutdown();
  g_gi_ready = false;
  g_level_shadow_ready = false;
  g_level_shadow_ran_at = 0;
  ff7rt::gi::Shutdown();
  ff7rt::shown_sky::Shutdown();
  ff7rt::sun_map::Shutdown();
  ff7rt::mist::Shutdown();
  g_reflections_ready = false;  // before the probes: their passes are on the probes' root signature
  g_reflections_failed = false;
  ff7rt::reflections::Shutdown();
  g_direct_ready = false;
  g_direct_view.store({});
  g_direct_failed = false;
  ff7rt::direct_light::Shutdown();
  g_probes_ready = false;
  ff7rt::probes::Shutdown();
  g_scan_ready = false;
  ff7rt::lamp_scan::Shutdown();
  {
    std::lock_guard lock(g_lamps_mutex);
    g_found_lamps.Clear();
  }
  g_fit_ready = false;
  ff7rt::scene_fit::Shutdown();
  g_sss_ready = false;
  ff7rt::sss_guide::Shutdown();
  g_blur_ready = false;
  ff7rt::blur_guide::Shutdown();
  g_motion_blur_ready = false;
  ff7rt::motion_blur::Shutdown();
  g_file_writer.Stop();
}

std::string VideoMemory() {
  if (g_adapter == nullptr) return "video memory unknown";
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (FAILED(g_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return "video memory unknown";
  char text[128];
  snprintf(text, sizeof(text), "video memory: budget %llu MB, in use %llu MB",
           static_cast<unsigned long long>(info.Budget >> 20),
           static_cast<unsigned long long>(info.CurrentUsage >> 20));
  return text;
}

// Why Ray Reconstruction does not run, for the log and the overlay: off in NPC Motion's settings, no DLSS in the
// game's (`dlss_ran`: its evaluations moved while we waited), or NPC Motion's own reason.
std::string RrWhyNot(bool wanted, bool dlss_ran) {
  if (wanted && !dlss_ran) return "Choose DLSS as the anti-aliasing method in the game's graphics options";
  char text[256] = {};
  if (auto& why = ff7r::links::RayReconstructionWhyNot(); why.Find() == ff7r::links::Found::kYes)
    why.fn(text, sizeof(text));
  return text[0] != 0 ? std::string(text) : std::string("it does not run");
}

void SetRrMissingWhy(const std::string& why) {
  std::lock_guard lock(g_rr_missing_mutex);
  g_rr_missing_why = why;
}

// The player's switch (ToggleKey), at every present.
void ToggleKeyAtPresent() {
  static bool toggle_key_down = false;
  if (g_toggle_key == 0 || !KeyPressed(g_toggle_key, toggle_key_down)) return;
  auto p = g_requested.load();
  p.enabled = !p.enabled;
  g_requested = p;
}

// Our lighting follows Ray Reconstruction (g_rr_missing): on at its first evaluation (the first: once ours have
// started, BeginStart); off, the game's lighting in its
// place, at once where NPC Motion has it off, else after 30 frames of ours with none (a frame left to the game's
// DLSS now and then keeps it); back at its next evaluation. A line in the log at each change, and one when the game
// draws its world while ours waits (at its first frame where it is off, else after 120). `frame`: the frames' count
// before this present, as our passes stamp it (OursRanLately).
// With our lighting switched off Ray Reconstruction is off as well (FF7RT_LightingWanted): nothing to say then, and
// nothing of ours starts. Switched on again, ours wait for its first evaluation as at the start.
void FollowRayReconstruction(uint64_t frame) {
  constexpr int kOffAfter = 30, kSayAfter = 120;
  constexpr int kFollowsAfter = 3;  // (our lighting just switched on: NPC Motion sees it at its next present)
  static uint64_t rr_seen = 0, dlss_seen = 0, world_seen = 0;
  static int without = 0, lines = 0;
  static bool said = false, no_link_said = false;
  if (!g_require_rr) {
    if (g_rr_missing.exchange(false)) SceneOnForOurs();
    return;
  }
  auto& runs = ff7r::links::RayReconstructionRuns();
  if (runs.Find() != ff7r::links::Found::kYes) {
    if (!no_link_said && frame > 600) {  // ReShade loads every add-on before the game's first frames
      no_link_said = true;
      SetRrMissingWhy("Enable NPC Motion with Load=1 in [NpcMotion] and restart the game.");
      g_part.Log(reshade::log::level::warning,
                 "Ray tracing stays off, the game's lighting in its place: NPC Motion, which runs Ray "
                 "Reconstruction, is not loaded (Load=1 in its section).");
    }
    return;
  }
  uint64_t dlss = 0;
  bool wanted = false;
  const uint64_t rr = runs.fn(&dlss, &wanted);
  const uint64_t world = g_sample_gi_dispatches.load(std::memory_order_relaxed);
  const bool rr_ran = rr != rr_seen, world_drawn = world != world_seen;
  rr_seen = rr;
  world_seen = world;
  if (!LightingWanted()) {
    if (!wanted && !g_rr_missing.exchange(true)) SceneOnForOurs();
    without = 0;
    said = false;
    SetRrMissingWhy({});
    return;
  }
  if (g_rr_missing.load(std::memory_order_relaxed)) {
    if (rr_ran && !g_ours_live.load(std::memory_order_relaxed)) {
      if (g_start_state.load(std::memory_order_acquire) != kStarted) {
        BeginStart();
        return;
      }
      g_ours_live = true;  // the lists reset from now on are ours too
    }
    if (rr_ran) {
      g_rr_missing = false;
      without = 0;
      said = false;
      SetRrMissingWhy({});
      SceneOnForOurs();
      if (lines++ < 40) g_part.Log(reshade::log::level::info, "Ray Reconstruction runs: ray tracing available.");
      return;
    }
    if (!world_drawn || said) return;
    if (++without == 1) dlss_seen = dlss;
    if (without < (wanted ? kSayAfter : kFollowsAfter)) return;
    said = true;
    const std::string why = RrWhyNot(wanted, dlss != dlss_seen);
    SetRrMissingWhy(why);
    if (lines++ < 40)
      g_part.Log(reshade::log::level::warning,
                 "Ray tracing waits for Ray Reconstruction, the game's lighting in its place: " + why + ".");
    return;
  }
  if (rr_ran) {
    without = 0;
    return;
  }
  const bool ours_ran =
      g_direct_ran_at.load(std::memory_order_relaxed) == frame ||
      g_gi_ran_at.load(std::memory_order_relaxed) == frame || g_local_ran_at.load(std::memory_order_relaxed) == frame ||
      g_sun_ran_at.load(std::memory_order_relaxed) == frame || g_ao_ran_at.load(std::memory_order_relaxed) == frame ||
      g_reflections_ran_at.load(std::memory_order_relaxed) == frame;
  if (!ours_ran) return;
  if (++without == 1) dlss_seen = dlss;
  if (wanted && without < kOffAfter) return;
  g_rr_missing = true;
  without = 0;
  said = true;
  SceneOnForOurs();
  const std::string why = RrWhyNot(wanted, dlss != dlss_seen);
  SetRrMissingWhy(why);
  if (lines++ < 40)
    g_part.Log(reshade::log::level::warning,
               "Ray tracing off until Ray Reconstruction runs again, the game's lighting in its place: " + why + ".");
}

// The game's frames so far, for the frame clock: its DLSS evaluations, the last it records of a frame's world before
// that is shown. Without NPC Motion's count of them, the dispatches of its ambient light.
uint64_t RenderedFrames() {
  if (auto& runs = ff7r::links::RayReconstructionRuns(); runs.Find() == ff7r::links::Found::kYes) {
    unsigned long long dlss = 0;
    bool wanted = false;
    runs.fn(&dlss, &wanted);
    if (dlss != 0) return dlss;
  }
  return g_sample_gi_dispatches.load(std::memory_order_relaxed);
}

// A film's steps and a test's cut count every present: the film shows what the screen does.
void AtShownFrame(command_queue* queue, swapchain* sc) {
  if (g_test_cut_in.load(std::memory_order_relaxed) > 0 && g_test_cut_in.fetch_sub(1, std::memory_order_relaxed) == 1)
    TestCut();
  if (g_frame_capture.Active() && queue != nullptr && sc != nullptr && sc->get_hwnd() != nullptr &&
      queue->get_device() != nullptr && queue->get_device()->get_api() == device_api::d3d12 &&
      (static_cast<uint32_t>(queue->get_type()) & static_cast<uint32_t>(command_queue_type::graphics)) != 0) {
    auto* dev = reinterpret_cast<ID3D12Device*>(queue->get_device()->get_native());
    auto* native_q = reinterpret_cast<ID3D12CommandQueue*>(queue->get_native());
    auto* bb = reinterpret_cast<ID3D12Resource*>(sc->get_current_back_buffer().handle);
    g_frame_capture.AtPresent(dev, native_q, bb, ColorSpaceName(sc->get_color_space()));
  }
}

// The cut lines and the film's key: also while ours have not started, as with the game's lighting all session.
void CaptureKeyAtPresent() {
  LogCutsWithoutRayReconstruction();
  static bool capture_key_down = false;
  if (g_capture_key != 0 && KeyPressed(g_capture_key, capture_key_down)) {
    if (g_frame_capture.Active()) {
      g_frame_capture.Cancel("cancelled by CaptureKey");
    } else {
      // Re-read DumpFolder and CaptureSequence from the ini on trigger so test sequences can change between runs.
      const std::wstring folder_text = g_part.ReadIniString(L"DumpFolder", L"");
      const fs::path folder = !folder_text.empty() ? fs::path(folder_text) : g_dump_folder;
      const std::string seq = ReadIniUtf8(L"CaptureSequence");
      ff7rt::frame_capture::Callbacks cb;
      cb.get_toggle = CaptureGetToggle;
      cb.set_toggle = CaptureSetToggle;
      cb.camera_cuts = CaptureCuts();
      cb.log = [](bool is_error, const std::string& msg) {
        g_part.Log(is_error ? reshade::log::level::warning : reshade::log::level::info, msg);
      };
      std::string err;
      g_frame_capture.Start(folder, seq.empty() ? g_capture_sequence : seq, FF7RT_COMMIT, std::move(cb), &err);
    }
  }
}

void OnPresent(command_queue* queue, swapchain* sc, const rect*, const rect*, uint32_t, const rect*) {
  if (g_ours_live.load(std::memory_order_acquire) || g_frame_capture.Active()) AtShownFrame(queue, sc);
  static uint64_t shown = 0;
  ++shown;
  static ff7rt::FrameClock frame_clock;
  if (!frame_clock.AtPresent(RenderedFrames())) return;
  const uint64_t frame = g_presents.fetch_add(1, std::memory_order_relaxed);
  FollowRayReconstruction(frame);
  if (!g_ours_live.load(std::memory_order_acquire)) {  // nothing of ours to tick, plan or log before they start
    ToggleKeyAtPresent();
    CaptureKeyAtPresent();
    ApplyProfile();
    return;
  }
  if (g_rr_fresh.load(std::memory_order_relaxed)) {  // (the capture toggle rr_fresh: RR's history anew, nothing else)
    auto& link = ff7r::links::TestCut();
    if (link.Find() == ff7r::links::Found::kYes) link.fn();
  }
  // Frame-time spikes (frame_spikes.hpp): this present's time since the one before, with what we did in that frame:
  // our callbacks' time by kind and the capture's builds and staging (the log's "Frame spikes" line a window).
  static ff7rt::FrameSpikes frame_spikes;
  static_assert(kSpikeValues <= ff7rt::FrameSpikes::kValues, "a frame's values fit FrameSpikes' array");
  {
    static uint64_t last_present = 0, last_ticks[kCbKinds] = {};
    static ff7rt::capture::Manager::Stats last_stats;
    static const double ticks_a_second = Frequency();
    const uint64_t present_now = Now();
    ff7rt::FrameSpikes::Values v = {};
    for (int k = 0; k < kCbKinds; ++k) {
      const uint64_t ticks = g_callback_ticks[k].load(std::memory_order_relaxed);
      v[1 + k] = 1e3 * static_cast<double>(ticks - last_ticks[k]) / ticks_a_second;
      v[0] += v[1 + k];
      last_ticks[k] = ticks;
    }
    if (g_manager_ready) {
      const ff7rt::capture::Manager::Stats st = g_manager.stats();
      const auto d = [](uint64_t now, uint64_t before) { return static_cast<double>(now - before); };
      v[kSpikeBlas] = d(st.blas_built, last_stats.blas_built);
      v[kSpikeBlasTriangles] = d(st.blas_triangles, last_stats.blas_triangles);
      v[kSpikeSectionsBuilt] = d(st.sections_built, last_stats.sections_built);
      v[kSpikeSectionsRefit] = d(st.sections_refit, last_stats.sections_refit);
      v[kSpikeCharactersBuilt] = d(st.characters_built, last_stats.characters_built);
      v[kSpikeDrawsStaged] = d(st.draws_staged, last_stats.draws_staged);
      v[kSpikeStageBytes] = d(st.stage_bytes, last_stats.stage_bytes);
      v[kSpikeSwaps] = d(st.first_builds + st.rebuilds_done, last_stats.first_builds + last_stats.rebuilds_done);
      v[kSpikeDraws] = d(st.draws, last_stats.draws);
      using ff7rt::capture::Manager;
      const auto ms = [&](Manager::CpuKind k) { return d(st.cpu_ns[k], last_stats.cpu_ns[k]) / 1e6; };
      v[kSpikeSceneWait] = ms(Manager::kCpuLightWait);
      v[kSpikeSceneOwn] = ms(Manager::kCpuLightOwn);
      v[kSpikeSceneBatch] = ms(Manager::kCpuLightBatch);
      v[kSpikeSceneBuild] = ms(Manager::kCpuLightScene);
      last_stats = st;
    }
    {
      static uint64_t last_light[kLightParts] = {};
      for (int k = 0; k < kLightParts; ++k) {
        const uint64_t ticks = g_light_ticks[k].load(std::memory_order_relaxed);
        v[kSpikeLight + k] = 1e3 * static_cast<double>(ticks - last_light[k]) / ticks_a_second;
        last_light[k] = ticks;
      }
      static uint64_t last_step[kGiSteps] = {};
      for (int k = 0; k < kGiSteps; ++k) {
        const uint64_t ticks = g_gi_step_ticks[k].load(std::memory_order_relaxed);
        v[kSpikeGiStep + k] = 1e3 * static_cast<double>(ticks - last_step[k]) / ticks_a_second;
        last_step[k] = ticks;
      }
    }
    {
      static uint64_t last_made = 0;
      static ff7r::Dxc::Stats last_parse;
      static ff7r::NameStats last_names;
      const uint64_t made = g_pipelines_made.load(std::memory_order_relaxed);
      const ff7r::Dxc::Stats parse = ff7r::Dxc::stats();
      const ff7r::NameStats names = ff7r::ContainsNameStats();
      v[kSpikePipelines] = static_cast<double>(made - last_made);
      v[kSpikeParses] = static_cast<double>(parse.parses - last_parse.parses);
      v[kSpikeParseMs] = static_cast<double>(parse.parse_ns - last_parse.parse_ns) / 1e6;
      v[kSpikeSearches] = static_cast<double>(names.searches - last_names.searches);
      v[kSpikeSearchMs] = static_cast<double>(names.search_ns - last_names.search_ns) / 1e6;
      last_made = made;
      last_parse = parse;
      last_names = names;
    }
    if (last_present != 0)
      frame_spikes.Add(1e3 * static_cast<double>(present_now - last_present) / ticks_a_second,
                       static_cast<double>(present_now) / ticks_a_second, v);
    last_present = present_now;
  }
  ff7rt::direct_light::Tick();
  ff7rt::reflections::Tick();
  ff7rt::water::Tick();
  ff7rt::probes::Tick();
  // The keys first: the manager plans the next frame's work at the present.
  ToggleKeyAtPresent();
  static bool sun_key_down = false, local_key_down = false, ao_key_down = false, gi_key_down = false;
  auto before_keys = g_requested.load();
  auto p = before_keys;
  const auto toggle = [&](int key, bool& down, lighting::Effect effect) {
    if (KeyPressed(key, down) && p.Selected(lighting::Mode::kRay)) p.Check(effect, !p.Checked(effect));
  };
  toggle(g_gi_key, gi_key_down, lighting::kGi);
  toggle(g_sun_key, sun_key_down, lighting::kSun);
  toggle(g_local_key, local_key_down, lighting::kLocal);
  static bool bounce_cache_key_down = false;
  if (KeyPressed(g_bounce_cache_key, bounce_cache_key_down)) {
    const bool on = !g_bounce_cache.load(std::memory_order_relaxed);
    g_bounce_cache = on;
    g_rr_hits = on ? 1u : 2u;
    g_part.Log(reshade::log::level::info, on ? "RR form: the bounce cache, one traced hit (build 53)."
                                             : "RR form: no bounce cache, two traced hits (build 52).");
  }
  static bool props_key_down = false;
  if (KeyPressed(g_props_key, props_key_down)) {
    const bool on = !g_props_as_environment.load(std::memory_order_relaxed);
    g_props_as_environment = on;
    g_part.Log(reshade::log::level::info,
               on ? "Characters' pass: the characters alone, the props the environment's (build 54)."
                  : "Characters' pass: the characters and props (build 53).");
  }
  static bool glossy_form_key_down = false;
  if (KeyPressed(g_glossy_form_key, glossy_form_key_down)) {
    const int form = g_rr_glossy_form.load(std::memory_order_relaxed);
    const int next = form == 0 ? 2 : form == 2 ? 3 : 0;  // build 59, build 56, the debug view
    g_rr_glossy_form = next;
    g_part.Log(reshade::log::level::info, std::string("Characters' glossy reflections: ") + GlossyFormName(next) + ".");
  }
  static bool face_shadows_key_down = false;
  if (KeyPressed(g_face_shadows_key, face_shadows_key_down)) {
    g_face_shadows = !g_face_shadows;
    g_manager.SetNonCasterSkinnedCast(g_face_shadows);
    g_part.Log(reshade::log::level::info, g_face_shadows ? "Faces cast our shadows (every face, eyes and lashes)."
                                                         : "Faces cast as in the game (most of them nothing).");
  }
  toggle(g_ao_key, ao_key_down, lighting::kAo);
  static bool quality_key_down = false;
  if (g_diagnostics && g_quality_key != 0 && KeyPressed(g_quality_key, quality_key_down)) {
    const uint32_t quality = (ActiveQuality() + 1) % kQualities;
    g_ambient_quality = quality;
    g_part.Log(reshade::log::level::info, std::string("Ray tracing quality preset: ") + QualityName(quality) + ".");
  }
  static bool reflections_key_down = false;
  toggle(g_reflections_key, reflections_key_down, lighting::kReflections);
  static bool rr_form_key_down = false;
  if (g_rr_effects != 0 && KeyPressed(g_rr_form_key, rr_form_key_down)) {
    g_rr_form = !g_rr_form;
    g_part.Log(
        reshade::log::level::info,
        g_rr_form ? "The RR form: each pixel's own samples a frame, nothing of ours averaged." : "DDGI probes only.");
  }
  static bool rr_character_key_down = false;
  if ((g_rr_effects & kRrAmbient) != 0 && KeyPressed(g_rr_character_key, rr_character_key_down)) {
    g_rr_character_on = !g_rr_character_on;
    g_part.Log(reshade::log::level::info,
               g_rr_character_on ? "The RR form's ambient light on the characters: their far field from the cascades."
                                 : "The RR form's ambient light on the characters: their rays all the way.");
  }
  static bool rr_far_key_down = false;
  if ((g_rr_effects & kRrAmbient) != 0 && KeyPressed(g_rr_far_key, rr_far_key_down)) {
    g_rr_far_on = !g_rr_far_on;
    g_part.Log(reshade::log::level::info, g_rr_far_on
                                              ? "The RR form's ambient light on the characters: their open directions."
                                              : "The RR form's ambient light on the characters: build 40's four rays.");
  }
  static bool rr_detail_key_down = false;
  static bool rr_detail_view_key_down = false;
  if ((g_rr_effects & kRrAmbient) != 0 && KeyPressed(g_rr_detail_view_key, rr_detail_view_key_down)) {
    g_rr_detail_view = !g_rr_detail_view;
    g_part.Log(reshade::log::level::info, g_rr_detail_view ? "The RR form's ambient light shows the detail pixels."
                                                           : "The RR form's ambient light shows the light.");
  }
  if ((g_rr_effects & kRrAmbient) != 0 && KeyPressed(g_rr_detail_key, rr_detail_key_down)) {
    g_rr_detail = !g_rr_detail;
    g_part.Log(reshade::log::level::info, g_rr_detail
                                              ? "The RR form's ambient light: the detail pixels as the characters."
                                              : "The RR form's ambient light: the detail pixels as the rest.");
  }
  static bool path_traced_key_down = false;
  if (g_path_traced_key != 0 && KeyPressed(g_path_traced_key, path_traced_key_down)) {
    p.mode = p.Path() ? lighting::Mode::kRay : lighting::Mode::kPath;
  }
  if (p != before_keys) g_requested.compare_exchange_strong(before_keys, p);
  CaptureKeyAtPresent();
  ApplyProfile();
  {
    const Timer timer(kCbPresent);
    if (g_manager_ready) {
      float direction[3] = {};
      if (g_settings.caster_image) {
        std::lock_guard lock(g_sun_light_mutex);
        if (g_sun_light.seen &&
            g_presents.load(std::memory_order_relaxed) - g_sun_light.last_present <= lighting::kPresentsLately)
          memcpy(direction, g_sun_light.to_sun, sizeof(direction));
      }
      g_manager.AtPresent(direction);
      // One log window per second can alias the palm's two-second sway.
      // Request extra samples only while filming at the normal grid or coarser.
      if (g_settings.caster_image && g_settings.wind_pose && g_settings.check_image && g_settings.check_step >= 4 &&
          g_log_seconds == 1 && g_frame_capture.Active() && frame % 12 == 0)
        g_manager.RequestCheck();
    }
  }
  static uint64_t window_start = Now();
  static uint64_t frames = 0, last_frames = 0, last_shown = shown;
  static uint64_t last_runs[ff7rt::kPassKinds] = {}, last_draws[3] = {};
  static uint64_t last_callback_ticks = 0, last_restores = 0, last_skip_restore = 0, last_skip_bindings = 0;
  static uint64_t last_kind_ticks[kCbKinds] = {};
  static const double frequency = Frequency();
  ++frames;
  // Build 50: each time our scene stops or starts fitting the view (scene_fit.hpp; session 82's doors: the window's
  // counts alone did not say what failed), a line with that judgement's points, at most 20 a log window.
  static uint32_t fit_logged = 0, fit_flips = 0;  // the verdict last logged; lines this window
  {
    ff7rt::scene_fit::Counts fit;
    if (g_fit_ready && ff7rt::scene_fit::Read(&fit) && fit.verdict != fit_logged) {
      fit_logged = fit.verdict;
      if (++fit_flips <= 20) {
        char flip[320];
        snprintf(flip, sizeof(flip),
                 "Our scene %s fitting the view: of %u points nearer than 100 m, ours within 1%% %u, nearer %u, "
                 "farther %u, no hit %u; %u seen past what the game does not show.",
                 fit.verdict != 0 ? "stopped" : "started", fit.points, fit.within, fit.nearer, fit.farther, fit.no_hit,
                 fit.through);
        g_part.Log(reshade::log::level::info, flip);
      }
      // UnfitSnapshots (tests): what the game shows where ours stopped fitting: one frame of the swapchain into
      // DumpFolder's unfit folder and a depth check now (its picture comes with the window's, numbered in its own
      // line), at most one every kUnfitSnapshotSeconds and UnfitSnapshots a run. The judgement is a few frames old: a
      // stretch that lasts is caught, a single frame's is not. While a capture runs (a route's film) only the check
      // is started: the film has the frame.
      static int unfit_taken = 0;
      static uint64_t unfit_last = 0;
      constexpr double kUnfitSnapshotSeconds = 2.0;
      if (fit.verdict != 0 && unfit_taken < g_unfit_snapshots && !g_dump_folder.empty() &&
          (unfit_last == 0 || (Now() - unfit_last) / frequency >= kUnfitSnapshotSeconds)) {
        unfit_last = Now();
        char step[32];
        snprintf(step, sizeof(step), "unfit%03d", ++unfit_taken);
        ff7rt::frame_capture::Callbacks cb;
        cb.get_toggle = CaptureGetToggle;
        cb.set_toggle = CaptureSetToggle;
        cb.log = [](bool is_error, const std::string& msg) {
          if (is_error) g_part.Log(reshade::log::level::warning, msg);
        };
        std::string err = "a capture is running, which has the frame";
        const bool started =
            !g_frame_capture.Active() && g_frame_capture.Start(g_dump_folder / "unfit", std::string(step) + ":1:2",
                                                               FF7RT_COMMIT, std::move(cb), &err);
        if (g_manager_ready) g_manager.RequestCheck();
        g_part.Log(reshade::log::level::info, "Unfit snapshot " + std::to_string(unfit_taken) +
                                                  (started ? ": the swapchain's frame into the dump folder's unfit/" +
                                                                 std::string(step) + ".raw, and a depth check now."
                                                           : ": a depth check now; no frame (" + err + ")."));
      }
    }
  }
  // Build 61: the newest judgement done on the GPU, with the instances it named, to the capture manager: a group the
  // game shows only where ours do not fit leaves our scene once the game stops drawing it (Manager::NoteFit).
  if (g_fit_ready && g_manager_ready) {
    ff7rt::scene_fit::Named named;
    if (ff7rt::scene_fit::ReadNamed(&named))
      g_manager.NoteFit(
          {named.record, named.verdict, named.serial, named.frame, named.names, ff7rt::scene_fit::kGridY, named.met});
  }
  // Build 63: the game's camera cuts, as NPC Motion counts them (its FF7NM_CameraCuts: a run of DLSS evaluations with
  // the game's history reset, the pause menu's opening and its close one each), read at the present of a cut's first
  // frame: a cut out of a view ours did not fit takes the groups only that view showed out of our scene at once
  // (Manager::NoteCut), so the first frame after the menu is lit by ours. Without NPC Motion, build 61's rule alone.
  if (g_manager_ready) {
    static ff7r::links::CameraCutsFn cuts_of = nullptr;
    static ff7r::links::InCameraCutFn in_cut = nullptr;  // build 63b: the run goes on (NPC Motion 2026-12-06 and later)
    static bool looked = false;
    static unsigned long long cuts_seen = 0;
    if (!looked) {
      looked = true;
      auto& cuts = ff7r::links::CameraCuts();
      auto& going_on = ff7r::links::InCameraCut();
      if (cuts.Find() == ff7r::links::Found::kYes) cuts_of = cuts.fn;
      if (going_on.Find() == ff7r::links::Found::kYes) in_cut = going_on.fn;
      g_part.Log(reshade::log::level::info,
                 cuts_of != nullptr ? "The game's camera cuts from NPC Motion (FF7NM_CameraCuts)."
                                    : "No camera cuts from NPC Motion (not loaded, or a build before 2026-12-06).");
      if (cuts_of != nullptr) cuts_seen = cuts_of();
    }
    if (cuts_of != nullptr) {
      const unsigned long long cuts = cuts_of();
      if (cuts != cuts_seen) {
        cuts_seen = cuts;
        g_manager.NoteCut();
        // Our own count of the frames since a cut (FramesSinceCut) against this one: 0 when this frame was a cut's
        // first there too. The first 24 said.
        static int said = 0;
        if (said < 24) {
          ++said;
          const uint32_t since = g_since_cut.load(std::memory_order_relaxed);
          g_part.Log(reshade::log::level::info,
                     "A camera cut by NPC Motion's count (" + std::to_string(cuts) +
                         ", the game's reset of its DLSS); by our own (the View's flag, the camera's jump) a cut's " +
                         (since == 0 ? std::string("first frame was this one too.")
                                     : "first frame was " + std::to_string(since) + " before this one."));
        }
      } else if (in_cut != nullptr && in_cut()) {
        g_manager.NoteCutGoesOn();
      }
    }
  }
  // Build 59: with GlossyMotionLog, a line a frame of the glossy parts' own motion and form (8 frames late).
  if (g_glossy_motion_log) {
    static uint32_t motion_logged = 0xFFFFFFFFu;
    static ff7rt::reflections::LightSums light;  // the hold's light, a line every kLightLogFrames frames
    ff7rt::reflections::MotionCounts motion;
    if (ff7rt::reflections::ReadMotion(&motion) && motion.frame != motion_logged) {
      motion_logged = motion.frame;
      g_part.Log(reshade::log::level::info, ff7rt::reflections::DescribeMotion(motion));
      light.Add(motion);
      if (light.frames >= ff7rt::reflections::kLightLogFrames) {
        g_part.Log(reshade::log::level::info, light.Describe());
        light = {};
      }
    }
  }
  const uint64_t now = Now();
  const double seconds = (now - window_start) / frequency;
  if (seconds < g_log_seconds) return;
  const double n = static_cast<double>(frames - last_frames);
  char line[2048];
  std::string text;
  snprintf(line, sizeof(line), "%.0f frames in %.1f s. Per frame:", n, seconds);
  text = line;
  for (int k = 1; k < ff7rt::kPassKinds; ++k) {
    const uint64_t runs = g_runs[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", ff7rt::PassName(static_cast<ff7rt::PassKind>(k)),
             (runs - last_runs[k]) / n, g_known_passes[k].load());
    text += line;
    last_runs[k] = runs;
  }
  const char* draw_names[] = {"", "skinned", "GPU scene"};
  for (int d = 1; d < 3; ++d) {
    const uint64_t draws = g_draws[d].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", draw_names[d], (draws - last_draws[d]) / n, g_known_draws[d].load());
    text += line;
    last_draws[d] = draws;
  }
  uint64_t ticks = 0, kind_ticks[kCbKinds];
  for (int k = 0; k < kCbKinds; ++k) ticks += kind_ticks[k] = g_callback_ticks[k].load();
  const auto us = [&](int k) { return 1e6 * (kind_ticks[k] - last_kind_ticks[k]) / frequency / n; };
  snprintf(line, sizeof(line),
           ". This add-on's callbacks: %.1f us a frame (pipelines %.1f, culling chains %.1f, base pass and masked "
           "prepass %.1f, character and prop draws %.1f, light draws %.1f, list closes %.1f, submissions %.1f, "
           "presents %.1f). ",
           1e6 * (ticks - last_callback_ticks) / frequency / n, us(kCbPipeline), us(kCbChain), us(kCbEnvironment),
           us(kCbDraw), us(kCbLight), us(kCbClose), us(kCbSubmit), us(kCbPresent));
  for (int k = 0; k < kCbKinds; ++k) last_kind_ticks[k] = kind_ticks[k];
  text += line;
  text += VideoMemory() + ".";
  if (shown - last_shown > frames - last_frames)
    text += " Shown: " + std::to_string(shown - last_shown) + " frames (frame generation).";
  g_part.Log(reshade::log::level::info, text);
  {  // Frame-time spikes (frame_spikes.hpp): the window's, our work a present, and in the worst of them.
    const ff7rt::FrameSpikes::Window w = frame_spikes.TakeWindow();
    const auto work = [](const ff7rt::FrameSpikes::Values& v) {
      char part[1400];
      snprintf(part, sizeof(part),
               "callbacks %.2f ms (pipelines %.2f, chains %.2f, environment %.2f, draws %.2f, light draws %.2f, "
               "closes %.2f, submissions %.2f, presents %.2f), the game's pipelines made %.2f (of their shaders "
               "dxcompiler parsed %.2f in %.2f ms and %.2f names were searched in %.2f ms, for all our parts), "
               "environment BLAS builds %.1f (%.0f K triangles), "
               "generations put in use %.2f, sections drawn %.0f, built %.1f, refit %.0f, characters built %.1f, "
               "draws staged %.0f (%.2f MB); the light draws: SampleGI %.2f, composites %.2f, sun %.2f, local lights "
               "%.2f, AO reader %.2f; in them the capture's scene: waiting for its lock %.2f, own draws %.2f, the "
               "batch %.2f, the scene %.2f; SampleGI's steps: bindings and the game's dispatch %.2f, the scene %.2f, "
               "the fit %.2f, lamps %.2f, the sky and the probes %.2f, the pixels %.2f, the rest %.2f",
               v[0], v[1 + kCbPipeline], v[1 + kCbChain], v[1 + kCbEnvironment], v[1 + kCbDraw], v[1 + kCbLight],
               v[1 + kCbClose], v[1 + kCbSubmit], v[1 + kCbPresent], v[kSpikePipelines], v[kSpikeParses],
               v[kSpikeParseMs], v[kSpikeSearches], v[kSpikeSearchMs], v[kSpikeBlas], v[kSpikeBlasTriangles] / 1e3,
               v[kSpikeSwaps], v[kSpikeDraws], v[kSpikeSectionsBuilt], v[kSpikeSectionsRefit], v[kSpikeCharactersBuilt],
               v[kSpikeDrawsStaged], v[kSpikeStageBytes] / 1048576.0,
               v[static_cast<size_t>(kSpikeLight) + kLightSampleGi],
               v[static_cast<size_t>(kSpikeLight) + kLightComposite], v[static_cast<size_t>(kSpikeLight) + kLightSun],
               v[static_cast<size_t>(kSpikeLight) + kLightLocal], v[static_cast<size_t>(kSpikeLight) + kLightAo],
               v[kSpikeSceneWait], v[kSpikeSceneOwn], v[kSpikeSceneBatch], v[kSpikeSceneBuild],
               v[static_cast<size_t>(kSpikeGiStep) + kGiSetup], v[static_cast<size_t>(kSpikeGiStep) + kGiScene],
               v[static_cast<size_t>(kSpikeGiStep) + kGiFit], v[static_cast<size_t>(kSpikeGiStep) + kGiLamps],
               v[static_cast<size_t>(kSpikeGiStep) + kGiProbes], v[static_cast<size_t>(kSpikeGiStep) + kGiPixels],
               v[static_cast<size_t>(kSpikeGiStep) + kGiRest]);
      return std::string(part);
    };
    snprintf(line, sizeof(line),
             "Frame spikes: %zu of %zu presents came later than %.1fx the median of the %zu before them and %.0f ms "
             "more (their time over those medians %.0f ms in all; the slowest present %.1f ms, the mean %.2f). A "
             "present's work, the mean: ",
             w.spikes, w.presents, ff7rt::FrameSpikes::kFactor, ff7rt::FrameSpikes::kRecent,
             ff7rt::FrameSpikes::kFloorMs, w.excess, w.slowest, w.ms);
    text = line + work(w.mean) + ".";
    snprintf(line, sizeof(line),
             " The most in one present: our callbacks %.2f ms, of them the pipelines' %.2f ms; the game's pipelines "
             "made %.0f, their shaders parsed by dxcompiler %.2f ms, names searched %.2f ms.",
             w.most[0], w.most[1 + kCbPipeline], w.most[kSpikePipelines], w.most[kSpikeParseMs],
             w.most[kSpikeSearchMs]);
    text += line;
    const double clock = static_cast<double>(now) / frequency;
    for (const ff7rt::FrameSpikes::Spike& s : w.worst) {
      snprintf(line, sizeof(line), " A spike of %.1f ms (median %.1f) %.1f s ago: ", s.ms, s.median, clock - s.at);
      text += line + work(s.values) + ".";
    }
    if (w.presents != 0 && !w.slowest_late) {
      const ff7rt::FrameSpikes::Spike& s = w.slowest_present;
      snprintf(line, sizeof(line), " The slowest present, no spike: %.1f ms (median %.1f) %.1f s ago: ", s.ms, s.median,
               clock - s.at);
      text += line + work(s.values) + ".";
    }
    g_part.Log(reshade::log::level::info, text);
  }
  if (g_manager_ready) {
    std::string skip_why;
    {
      std::lock_guard lock(g_skip_mutex);
      skip_why = g_skip_why;
    }
    snprintf(line, sizeof(line),
             "Chain surveys with the game's state put back: %llu; skipped, state not restorable: %llu, bindings not "
             "found: %llu%s%s. Pipelines with an environment pass's names but other declarations: %u",
             static_cast<unsigned long long>(g_restores.load() - last_restores),
             static_cast<unsigned long long>(g_skipped_restore.load() - last_skip_restore),
             static_cast<unsigned long long>(g_skipped_bindings.load() - last_skip_bindings),
             skip_why.empty() ? "" : " (last: ", skip_why.empty() ? "" : (skip_why + ")").c_str(), g_unmatched.load());
    text = line;
    {
      std::lock_guard lock(g_unmatched_mutex);
      if (!g_unmatched_why.empty()) text += " (last: " + g_unmatched_why + ")";
    }
    g_part.Log(reshade::log::level::info, text + ".");
    {
      // The kept mesh pass surveys that ran before a compute dispatch of the game's instead of at their list's close
      // (ReplayKept), only in windows that had any.
      static uint64_t last_replays = 0, last_early = 0, last_dropped = 0;
      const ff7rt::capture::Manager::Stats st = g_manager.stats();
      const uint64_t replays = g_replays.load();
      if (replays != last_replays || st.replays_early != last_early || st.replays_dropped != last_dropped) {
        snprintf(line, sizeof(line),
                 "Mesh pass surveys and captures run before a compute dispatch of the game's: %llu, in %llu replays "
                 "with its state put back; kept dispatches dropped there (another descriptor heap, or state not "
                 "restorable): %llu.",
                 static_cast<unsigned long long>(st.replays_early - last_early),
                 static_cast<unsigned long long>(replays - last_replays),
                 static_cast<unsigned long long>(st.replays_dropped - last_dropped));
        g_part.Log(reshade::log::level::info, line);
      }
      last_replays = replays;
      last_early = st.replays_early;
      last_dropped = st.replays_dropped;
    }
    {
      static uint64_t last_held = 0, last_drawn = 0;
      const uint64_t held = g_batches_held.load(), drawn = g_batches_drawn.load();
      snprintf(line, sizeof(line),
               "The level at once: batches surveyed with all the groups they hold, drawn or not: %llu; whose count was "
               "not read, with the drawn ones alone: %llu (the last: pass %u, step %u, number %u).",
               static_cast<unsigned long long>(held - last_held), static_cast<unsigned long long>(drawn - last_drawn),
               static_cast<uint32_t>(g_batch_unread.load() >> 8 & 0xFF),
               static_cast<uint32_t>(g_batch_unread.load() & 0xFF), static_cast<uint32_t>(g_batch_unread.load() >> 32));
      if (held != last_held || drawn != last_drawn) g_part.Log(reshade::log::level::info, line);
      last_held = held;
      last_drawn = drawn;
    }
    {
      static uint64_t last_recorded = 0, last_skipped = 0, last_not_casting = 0, last_caster_draws = 0, last_masked = 0,
                      last_shadow = 0, last_left_out = 0, last_shadow_other = 0;
      std::string draw_why;
      {
        std::lock_guard lock(g_draw_skip_mutex);
        draw_why = g_draw_skip_why;
      }
      const uint64_t recorded = g_draws_recorded.load(), skipped = g_draws_skipped.load(),
                     not_casting = g_draws_not_casting.load(), caster_draws = g_caster_draws.load(),
                     masked = g_draws_masked.load(), shadow = g_draws_shadow.load(),
                     left_out = g_draws_noncasting_left_out.load(), shadow_other = g_shadow_draws_other.load();
      size_t casters = 0;
      {
        std::lock_guard lock(g_casters_mutex);
        casters = g_casters.size();
      }
      snprintf(line, sizeof(line),
               "Character and prop draws recorded: %llu (of the shadow passes %llu; casting no shadow in the game, "
               "for a check %llu, left out with none wanted %llu; with their mask %llu); skipped %llu%s%s. Skinned "
               "and GPU scene pipelines whose inputs are not the known ones: %u. Shadow depth draws %llu (no "
               "character's or prop's %llu), pipelines %u; sections that cast %zu.",
               static_cast<unsigned long long>(recorded - last_recorded),
               static_cast<unsigned long long>(shadow - last_shadow),
               static_cast<unsigned long long>(not_casting - last_not_casting),
               static_cast<unsigned long long>(left_out - last_left_out),
               static_cast<unsigned long long>(masked - last_masked),
               static_cast<unsigned long long>(skipped - last_skipped),
               draw_why.empty() ? "" : " (last: ", draw_why.empty() ? "" : (draw_why + ")").c_str(),
               g_draw_layouts_unknown.load(), static_cast<unsigned long long>(caster_draws - last_caster_draws),
               static_cast<unsigned long long>(shadow_other - last_shadow_other), g_known_shadow_depth.load(), casters);
      g_part.Log(reshade::log::level::info, line);
      last_shadow_other = shadow_other;
      last_recorded = recorded;
      last_skipped = skipped;
      last_not_casting = not_casting;
      last_caster_draws = caster_draws;
      last_masked = masked;
      last_shadow = shadow;
      last_left_out = left_out;
    }
    {
      static uint64_t last_projections = 0, last_sun_draws = 0, last_passes = 0, last_skipped = 0;
      std::string sun_why;
      {
        std::lock_guard lock(g_sun_skip_mutex);
        sun_why = g_sun_skip_why;
      }
      const uint64_t projections = g_sun_projection_draws.load(), sun_draws = g_sun_draws.load(),
                     passes = g_sun_passes.load(), skipped = g_sun_skipped.load();
      snprintf(line, sizeof(line),
               "Sun shadows %s: sun draws %llu, our passes %llu, skipped %llu%s%s; shadow projection draws %llu. "
               "Pipelines: sun light %u, sun projections %u, sun light layouts not understood %u. Views whose frame "
               "index could not be read %llu.",
               !g_screen_ready ? "not available"
               : SunOn()       ? "ours"
                               : "the game's",
               static_cast<unsigned long long>(sun_draws - last_sun_draws),
               static_cast<unsigned long long>(passes - last_passes),
               static_cast<unsigned long long>(skipped - last_skipped),
               sun_why.empty() ? "" : " (last: ", sun_why.empty() ? "" : (sun_why + ")").c_str(),
               static_cast<unsigned long long>(projections - last_projections), g_known_sun_lights.load(),
               g_known_sun_projections.load(), g_sun_layouts_unknown.load(),
               static_cast<unsigned long long>(g_view_frames_unread.load()));
      std::string sun_line = line;
      static uint64_t last_whole_suns = 0;
      if (const uint64_t suns = g_whole_suns.load(); suns != last_whole_suns)
        sun_line += " Drawn whole on the cast that the artists take it off: " +
                    std::to_string(suns - std::exchange(last_whole_suns, suns)) + ".";
      static uint64_t last_copies = 0, last_whole = 0, last_uncopied = 0;
      const uint64_t copies = g_level_shadow_copies.load(), whole = g_level_shadow_whole.load(),
                     uncopied = g_level_shadow_skipped.load();
      if (copies != last_copies || uncopied != last_uncopied) {
        const float from = g_level_shadow_from.load() * 0.01f;
        snprintf(line, sizeof(line),
                 " The level's shadow map copied in %llu frames, the whole of it in %llu; it counts from %.1f m on, "
                 "wholly from %.1f m.",
                 static_cast<unsigned long long>(copies - last_copies),
                 static_cast<unsigned long long>(whole - last_whole), from, from + g_level_shadow_over.load() * 0.01f);
        sun_line += line;
        // Whose map it is: one of another light than the sun is asked by nothing (sun_map.hlsli).
        float to_sun[3], along[3];
        bool have_sun;
        {
          std::lock_guard lock(g_sun_light_mutex);
          have_sun = g_sun_light.seen;
          memcpy(to_sun, g_sun_light.to_sun, sizeof(to_sun));
        }
        {
          std::lock_guard lock(g_level_shadow_mutex);
          memcpy(along, g_level_shadow_along, sizeof(along));
        }
        if (have_sun) {
          const float with = -(along[0] * to_sun[0] + along[1] * to_sun[1] + along[2] * to_sun[2]);
          snprintf(line, sizeof(line), " Its light is %.2f degrees from the sun.",
                   std::acos(std::clamp(with, -1.0f, 1.0f)) * 57.29578f);
          sun_line += line;
        }
        if (uncopied != last_uncopied) {
          std::lock_guard lock(g_level_shadow_mutex);
          sun_line += " Not copied in " + std::to_string(uncopied - last_uncopied) + ": " + g_level_shadow_why + ".";
        }
      }
      last_copies = copies;
      last_whole = whole;
      last_uncopied = uncopied;
      g_part.Log(reshade::log::level::info, sun_line);
      last_projections = projections;
      last_sun_draws = sun_draws;
      last_passes = passes;
      last_skipped = skipped;
    }
    {
      static uint64_t last_local_proj = 0, last_local_shad = 0, last_local_passes = 0, last_local_unsh = 0,
                      last_local_skip = 0;
      std::string local_why;
      {
        std::lock_guard lock(g_local_skip_mutex);
        local_why = g_local_skip_why;
      }
      const uint64_t lproj = g_local_projection_draws.load(), lshad = g_local_shadowed_draws.load(),
                     lpass = g_local_passes.load(), lunsh = g_local_unshadowed_passes.load(),
                     lskip = g_local_skipped.load();
      snprintf(line, sizeof(line),
               "Local shadows %s (unshadowed %s): shadowed draws %llu, Tier 1 passes %llu, Tier 2 passes %llu, "
               "skipped %llu%s%s; local projection draws %llu. Pipelines: local projections %u.",
               !g_screen_ready ? "not available"
               : LocalOn()     ? "ours"
                               : "the game's",
               g_local_unshadowed || BouncedOn() ? "on" : "off",
               static_cast<unsigned long long>(lshad - last_local_shad),
               static_cast<unsigned long long>(lpass - last_local_passes),
               static_cast<unsigned long long>(lunsh - last_local_unsh),
               static_cast<unsigned long long>(lskip - last_local_skip),
               local_why.empty() ? "" : " (last: ", local_why.empty() ? "" : (local_why + ")").c_str(),
               static_cast<unsigned long long>(lproj - last_local_proj), g_known_local_projections.load());
      g_part.Log(reshade::log::level::info, line);
      last_local_proj = lproj;
      last_local_shad = lshad;
      last_local_passes = lpass;
      last_local_unsh = lunsh;
      last_local_skip = lskip;
    }
    {
      static uint64_t last_resolves = 0, last_readers = 0, last_passes = 0, last_skipped = 0;
      std::string ao_why;
      {
        std::lock_guard lock(g_ao_skip_mutex);
        ao_why = g_ao_skip_why;
      }
      char spacing_text[48];
      snprintf(spacing_text, sizeof(spacing_text), "%.2f x the probes' spacing", g_probes_ao_spacing);
      const std::string ao_radius_now =
          ProbesLight() ? std::string(spacing_text)
                        : std::to_string(static_cast<int>(g_ao_radius.load(std::memory_order_relaxed))) + " cm";
      const uint64_t resolves = g_ao_resolves.load(), readers = g_ao_first_readers.load(), passes = g_ao_passes.load(),
                     skipped = g_ao_skipped.load();
      snprintf(line, sizeof(line),
               "AO %s (%u rays a pixel, radius now %s, strength %.2f, power %.2f): the game's resolves %llu, "
               "first readers after them %llu, our passes %llu, skipped %llu%s%s. Pipelines: AO resolves %u, AO "
               "readers %u, their layouts not understood %u.",
               !g_screen_ready   ? "not available"
               : AoOn()          ? "ours"
               : AmbientTraced() ? "the game's beside our bounced light and reflections"
                                 : "the game's",
               AoRayCount(),
               ao_radius_now.c_str(),  // as the AO's pass takes it (addon_passes.cpp)
               g_ao_strength.load(std::memory_order_relaxed), g_ao_power,
               static_cast<unsigned long long>(resolves - last_resolves),
               static_cast<unsigned long long>(readers - last_readers),
               static_cast<unsigned long long>(passes - last_passes),
               static_cast<unsigned long long>(skipped - last_skipped),
               ao_why.empty() ? "" : " (last: ", ao_why.empty() ? "" : (ao_why + ")").c_str(),
               g_known_ao_resolves.load(), g_known_ao_readers.load(), g_ao_layouts_unknown.load());
      g_part.Log(reshade::log::level::info, line);
      last_resolves = resolves;
      last_readers = readers;
      last_passes = passes;
      last_skipped = skipped;
    }
    if (auto& runs = ff7r::links::RayReconstructionRuns(); runs.fn != nullptr) {
      static unsigned long long last_dlss = 0, last_rr = 0;
      unsigned long long dlss = 0;
      bool wanted = false;
      const unsigned long long rr = runs.fn(&dlss, &wanted);
      snprintf(line, sizeof(line), "DLSS this window: %llu evaluations, %llu by Ray Reconstruction (%s).",
               dlss - last_dlss, rr - last_rr, wanted ? "on" : "off");
      g_part.Log(reshade::log::level::info, line);
      last_dlss = dlss;
      last_rr = rr;
    }
    if (g_known_subsurface.load() > 0) {
      static uint64_t last_sdraws = 0, last_spasses = 0, last_sskip = 0, last_cuts[4] = {};
      std::string s_why;
      {
        std::lock_guard lock(g_sss_mutex);
        s_why = g_sss_skip_why;
      }
      const uint64_t sd = g_sss_draws.load(), sp = g_sss_passes.load(), ss = g_sss_skipped.load();
      const uint64_t cuts[4] = {g_view_cut_frames.load(), g_jump_cut_frames.load(), g_late_cut_frames.load(),
                                g_updates_at_once.load()};
      const bool said = ss != last_sskip && !s_why.empty();
      snprintf(line, sizeof(line),
               "Subsurface guide for Ray Reconstruction: the game's recombine draws %llu, guides made %llu, skipped "
               "%llu%s%s. Camera cuts' first frames: %llu by the View's flag, %llu by the camera's jump, %llu known a "
               "frame late (the game's reset of its DLSS); the probes updated at once in %llu.",
               static_cast<unsigned long long>(sd - last_sdraws), static_cast<unsigned long long>(sp - last_spasses),
               static_cast<unsigned long long>(ss - last_sskip), said ? " (last: " : "",
               said ? (s_why + ")").c_str() : "", static_cast<unsigned long long>(cuts[0] - last_cuts[0]),
               static_cast<unsigned long long>(cuts[1] - last_cuts[1]),
               static_cast<unsigned long long>(cuts[2] - last_cuts[2]),
               static_cast<unsigned long long>(cuts[3] - last_cuts[3]));
      g_part.Log(reshade::log::level::info, line);
      last_sdraws = sd;
      last_spasses = sp;
      last_sskip = ss;
      for (int k = 0; k < 4; ++k) last_cuts[k] = cuts[k];
    }
    if (g_known_blurs[0].load() + g_known_blurs[1].load() > 0) {
      static uint64_t last_blurs[5] = {};
      std::string b_why;
      {
        std::lock_guard lock(g_sss_mutex);
        b_why = g_blur_skip_why;
      }
      const uint64_t blurs[5] = {g_blurs_kept[0].load(), g_blurs_kept[1].load(), g_blur_guides.load(),
                                 g_blur_skipped.load(), g_motion_blurs.load()};
      snprintf(line, sizeof(line),
               "Blur guide for Ray Reconstruction: made %llu; the motion blur after it: %llu; the colour kept before "
               "the depth of field %llu, before the motion blur %llu, skipped %llu",
               static_cast<unsigned long long>(blurs[2] - last_blurs[2]),
               static_cast<unsigned long long>(blurs[4] - last_blurs[4]),
               static_cast<unsigned long long>(blurs[0] - last_blurs[0]),
               static_cast<unsigned long long>(blurs[1] - last_blurs[1]),
               static_cast<unsigned long long>(blurs[3] - last_blurs[3]));
      g_part.Log(reshade::log::level::info,
                 line + (blurs[3] != last_blurs[3] && !b_why.empty() ? " (last: " + b_why + ")." : std::string(".")));
      std::copy(blurs, blurs + 5, last_blurs);
    }
    if (g_known_water.load() > 0) {
      static uint64_t last_wdraws = 0, last_wpasses = 0, last_wskip = 0;
      std::string w_why, w_skip_why;
      {
        std::lock_guard lock(g_water_mutex);
        w_why = g_water_why;
        w_skip_why = g_water_skip_why;
      }
      const uint64_t wd = g_water_draws.load(), wp = g_water_passes.load(), ws = g_water_skipped.load();
      if (ws == last_wskip) w_skip_why.clear();
      snprintf(line, sizeof(line),
               "Water reflections: draws %llu, passes %llu, skipped %llu%s%s. Pipelines: known %u, clones %u, "
               "refused %u%s%s. Binds before the clones were ready: %llu.",
               static_cast<unsigned long long>(wd - last_wdraws), static_cast<unsigned long long>(wp - last_wpasses),
               static_cast<unsigned long long>(ws - last_wskip),
               w_skip_why.empty() ? "" : " (last: ", w_skip_why.empty() ? "" : (w_skip_why + ")").c_str(),
               g_known_water.load(), g_water_clones.load(), g_water_refused.load(),
               w_why.empty() ? "" : " (last: ", w_why.empty() ? "" : (w_why + ")").c_str(),
               static_cast<unsigned long long>(g_water_early_binds.load()));
      g_part.Log(reshade::log::level::info, line);
      last_wdraws = wd;
      last_wpasses = wp;
      last_wskip = ws;
    }
    {
      // Whether our scene fits the views (scene_fit.hpp): the window's judgements (as of a few frames ago) and the
      // last one's points.
      static uint32_t last_fitted = 0, last_unfitted = 0, last_inside = 0;
      ff7rt::scene_fit::Counts fit;
      if (g_fit_ready && ff7rt::scene_fit::Read(&fit)) {
        snprintf(line, sizeof(line),
                 "Our scene %s the view: judged to fit %u times this window, not to %u; the last judgement's %u points "
                 "nearer than 100 m: ours within 1%% %u, nearer %u, farther %u, no hit %u; %u seen past what the game "
                 "does not show (the camera inside a mesh in %u of the window's judgements); the rays of %u pixels "
                 "started over our older copy of their surface.",
                 fit.verdict == 0 ? "fits" : "does not fit", fit.fitted - last_fitted, fit.unfitted - last_unfitted,
                 fit.points, fit.within, fit.nearer, fit.farther, fit.no_hit, fit.through, fit.inside - last_inside,
                 fit.lifted);
        g_part.Log(reshade::log::level::info, line);
        last_fitted = fit.fitted;
        last_unfitted = fit.unfitted;
        last_inside = fit.inside;
      }
    }
    {
      static uint64_t last_dispatches = 0, last_passes = 0, last_skipped = 0, last_binds = 0;
      std::string gi_why, refused_why;
      {
        std::lock_guard lock(g_gi_mutex);
        gi_why = g_gi_skip_why;
        refused_why = g_composite_why;
      }
      const uint64_t dispatches = g_sample_gi_dispatches.load(), passes = g_gi_passes.load(),
                     skipped = g_gi_skipped.load(), binds = g_clone_binds.load();
      if (skipped == last_skipped) gi_why.clear();
      snprintf(line, sizeof(line),
               "Ambient light %s (%s): SampleGI's dispatches %llu, our passes %llu, skipped %llu%s%s; "
               "the composite's clone bound %llu times. Pipelines: composites %u (patched %u, refused %u%s%s), "
               "SampleGI %u.",
               !g_gi_ready ? "not available"
               : GiOn()    ? "ours"
                           : "the game's",
               AmbientEngineName(ActiveAmbientEngine()), static_cast<unsigned long long>(dispatches - last_dispatches),
               static_cast<unsigned long long>(passes - last_passes),
               static_cast<unsigned long long>(skipped - last_skipped),
               gi_why.empty() ? "" : " (last: ", gi_why.empty() ? "" : (gi_why + ")").c_str(),
               static_cast<unsigned long long>(binds - last_binds), g_known_composites.load(),
               g_composite_clones.load(), g_composite_refused.load(), refused_why.empty() ? "" : ": ",
               refused_why.c_str(), g_known_sample_gi.load());
      std::string gi_line = line;
      // The sky our rays find (sky.hpp), and the view.
      if (g_gi_ready && g_sky_known.load(std::memory_order_relaxed)) {
        const auto by = static_cast<ff7rt::Sky::By>(g_sky_by.load(std::memory_order_relaxed));
        snprintf(line, sizeof(line),
                 " The sky %.3g %.3g %.3g nits (%s), the picture's %.3g (if clear %.3g); pre-exposure %.3g.",
                 g_sky_nits[0].load(std::memory_order_relaxed), g_sky_nits[1].load(std::memory_order_relaxed),
                 g_sky_nits[2].load(std::memory_order_relaxed),
                 by == ff7rt::Sky::By::kSun       ? "by the sun"
                 : by == ff7rt::Sky::By::kClouds  ? "by the clouds before the sun"
                 : by == ff7rt::Sky::By::kPicture ? "as the picture shows it"
                                                  : "no sun, and none seen yet",
                 g_sky_shown[0].load(std::memory_order_relaxed), g_sky_shown[1].load(std::memory_order_relaxed),
                 g_view_exposure.load(std::memory_order_relaxed));
        gi_line += line;
        float eye[6];
        for (int i = 0; i < 6; ++i) eye[i] = g_view_camera[i].load(std::memory_order_relaxed);
        constexpr float kDegrees = 57.29578f;
        snprintf(line, sizeof(line), " Camera at %.0f %.0f %.0f, heading %.1f, pitch %.1f.", eye[0], eye[1], eye[2],
                 std::atan2(eye[4], eye[3]) * kDegrees, std::atan2(eye[5], std::hypot(eye[3], eye[4])) * kDegrees);
        gi_line += line;
        if (const uint32_t misty = g_mist_fills.exchange(0, std::memory_order_relaxed); misty > 0) {
          snprintf(line, sizeof(line), " The game's mist in our mirrors (%u frames).", misty);
          gi_line += line;
        } else {
          std::lock_guard lock(g_gi_mutex);
          gi_line += " No mist in our mirrors: " + g_mist_why + ".";
        }
      }
      // The sun it shines, as read at the sun's light draw (DeferredLightUniforms' Color and Direction).
      SunLight sun;
      {
        std::lock_guard lock(g_sun_light_mutex);
        sun = g_sun_light;
      }
      const uint64_t now_present = g_presents.load(std::memory_order_relaxed);
      if (NeedsProbes() && sun.seen && now_present - sun.last_present <= lighting::kPresentsLately) {
        snprintf(line, sizeof(line), " The sun %.0f %.0f %.0f lux, toward %.3f %.3f %.3f.", sun.color[0], sun.color[1],
                 sun.color[2], sun.to_sun[0], sun.to_sun[1], sun.to_sun[2]);
        gi_line += line;
        gi_line += " " + SunScaleLine(sun.scale);
      } else if (NeedsProbes()) {
        gi_line += " No active sun in this view.";
      }
      g_part.Log(reshade::log::level::info, gi_line);
      last_dispatches = dispatches;
      last_passes = passes;
      last_skipped = skipped;
      last_binds = binds;
    }
    if (Profile().Path() || g_direct_passes.load(std::memory_order_relaxed) > 0 ||
        g_direct_skipped.load(std::memory_order_relaxed) > 0) {
      static uint64_t last_dir_p = 0, last_dir_s = 0, last_sk_ll = 0, last_sk_lp = 0, last_sk_sl = 0;
      const uint64_t dp = g_direct_passes.load(), ds = g_direct_skipped.load(), sll = g_skipped_local_lights.load(),
                     slp = g_skipped_local_projections.load(), ssl = g_skipped_sun_lights.load();
      static uint64_t last_late = 0;
      const uint64_t late = g_direct_judged_late.load();
      std::string dir_why, late_why;
      {
        std::lock_guard lock(g_direct_mutex);
        dir_why = g_direct_skip_why;
        if (late != last_late) late_why = " (last: " + g_direct_judge_why + ")";
      }
      if (ds == last_dir_s) dir_why.clear();
      snprintf(line, sizeof(line),
               "Direct light in one pass %s: our passes %llu, skipped %llu%s%s; game draws skipped: local "
               "lights %llu, local projections %llu, sun %llu; our scene judged after them %llu times%s, before them "
               "%llu in all; %llu of %llu views marked with their base colour.",
               g_direct_failed.load()       ? "not available"
               : PathTracedActive()         ? "on"
               : DirectLightsWanted() == 0u ? "off"
               : DirectLightsWanted() == 1u ? "on for ray tracing's lamps"
                                            : "on for ray tracing's lamps and sun",
               dp - last_dir_p, ds - last_dir_s, dir_why.empty() ? "" : " — ", dir_why.c_str(), sll - last_sk_ll,
               slp - last_sk_lp, ssl - last_sk_sl, late - last_late, late_why.c_str(), g_direct_judged_first.load(),
               g_marks_coloured.load(), g_marks.load());
      g_part.Log(reshade::log::level::info, line);
      last_late = late;
      last_dir_p = dp;
      last_dir_s = ds;
      last_sk_ll = sll;
      last_sk_lp = slp;
      last_sk_sl = ssl;
    }
    {
      // Stage 6's reflections: the game's SSR draws, our rays at SampleGI and the rest at the composite, those skipped.
      static uint64_t last_ssr = 0, last_rays = 0, last_joint = 0, last_resolves = 0, last_skipped = 0,
                      last_emissive = 0;
      std::string reflect_why, specular_why;
      {
        std::lock_guard lock(g_reflections_mutex);
        reflect_why = g_reflections_skip_why;
        specular_why = g_specular_why;
      }
      const uint64_t joint = g_joint_passes.load();
      const uint64_t ssr = g_ssr_draws.load(), rays = g_reflection_rays.load(), resolves = g_reflection_resolves.load(),
                     skipped = g_reflections_skipped.load(), emissive_p = g_emissive_passes.load();
      if (skipped == last_skipped) reflect_why.clear();
      snprintf(
          line, sizeof(line),
          "Reflections (stage 6) %s (emissive %s, %llu passes): the game's SSR draws %llu, our rays %llu, ours "
          "into its SSR texture %llu, skipped %llu%s%s. Pipelines: the game's SSR %u; composite clones with the "
          "specular path %u, refused it %u%s%s. RT GI and reflections sampled together %llu times. SSR draws that read "
          "no motion vectors: %llu.",
          g_reflections_failed.load() ? "not available"
          : ReflectionsOn()           ? "ours"
                                      : "the game's",
          g_emissive_reflections.load(std::memory_order_relaxed) ? "on" : "off",
          static_cast<unsigned long long>(emissive_p - last_emissive), static_cast<unsigned long long>(ssr - last_ssr),
          static_cast<unsigned long long>(rays - last_rays), static_cast<unsigned long long>(resolves - last_resolves),
          static_cast<unsigned long long>(skipped - last_skipped),
          reflect_why.empty() ? "" : " (last: ", reflect_why.empty() ? "" : (reflect_why + ")").c_str(),
          g_known_ssr.load(), g_specular_clones.load(), g_specular_refused.load(), specular_why.empty() ? "" : ": ",
          specular_why.c_str(), static_cast<unsigned long long>(joint - last_joint),
          static_cast<unsigned long long>(g_ssr_unmoved.exchange(0)));
      g_part.Log(reshade::log::level::info, line);
      last_ssr = ssr;
      last_joint = joint;
      last_rays = rays;
      last_resolves = resolves;
      last_skipped = skipped;
      last_emissive = emissive_p;
    }
    {
      // The game's passes ours replace (docs/plan.md, "The game's passes ours replace" and "..., as the default"): the
      // draws recorded under our scene's fit predicate (skipped where it fits), and the shadow maps' test.
      static uint64_t last[6] = {};
      const uint64_t skips[6] = {g_skipped_ssr.load(),          g_skipped_ao_draws.load(),
                                 g_skipped_ao_resolves.load(),  g_skipped_sun_projections.load(),
                                 g_skipped_shadow_draws.load(), g_skipped_shadow_dispatches.load()};
      bool moved = false;
      for (int i = 0; i < 6; ++i) moved = moved || skips[i] != last[i];
      const uint32_t shadows = g_skip_shadows.load(std::memory_order_relaxed);
      const bool on = g_skip_ssr || g_skip_ao || g_skip_sun_projection || shadows != 0;
      if (on || moved) {
        const char* shadow_maps[4] = {"none", "every map", "the sun's atlas", "the lamps' maps"};
        snprintf(
            line, sizeof(line),
            "The game's passes ours replace (SSR %s, AO %s, the sun's projection %s), under our scene's fit "
            "predicate: SSR draws %llu, AO main draws and blurs %llu, AO resolves %llu, sun projections %llu. "
            "Shadow maps skipped (a test: %s): shadow draws %llu, shadow mesh dispatches %llu. Pipelines: AO main "
            "draws %u.",
            g_skip_ssr ? "on" : "off", g_skip_ao ? "on" : "off", g_skip_sun_projection ? "on" : "off",
            static_cast<unsigned long long>(skips[0] - last[0]), static_cast<unsigned long long>(skips[1] - last[1]),
            static_cast<unsigned long long>(skips[2] - last[2]), static_cast<unsigned long long>(skips[3] - last[3]),
            shadow_maps[std::min(shadows, 3u)], static_cast<unsigned long long>(skips[4] - last[4]),
            static_cast<unsigned long long>(skips[5] - last[5]), g_known_ao_mains.load());
        g_part.Log(reshade::log::level::info, line);
      }
      for (int i = 0; i < 6; ++i) last[i] = skips[i];
    }
    {
      // Stage 5's lamps: the window's most drawn and kept, the drops, the draws and reads.
      static uint64_t last_lamp_draws = 0, last_failed = 0;
      LampWindow w;
      size_t logged = 0;
      {
        std::lock_guard lock(g_lamps_mutex);
        w = g_lamp_window;
        g_lamp_window = LampWindow{};
        logged = g_lamps_logged.size();
      }
      const uint64_t patterns = g_patterns_saved.exchange(0), missed = g_patterns_failed.exchange(0);
      if (patterns || missed) {
        snprintf(line, sizeof(line), "Lamp patterns this window: %llu captured, %llu left with the game.",
                 static_cast<unsigned long long>(patterns), static_cast<unsigned long long>(missed));
        g_part.Log(reshade::log::level::info, line);
      }
      const uint64_t draws = g_lamp_draws.load(), failed = g_lamp_reads_failed.load();
      if (draws != last_lamp_draws || w.updates != 0) {
        snprintf(
            line, sizeof(line),
            "Lamps (%s): local light draws %llu (uniforms not read %llu), at %u SampleGIs at most %u drawn and "
            "%u kept, %u of them marked, %u gone still given; at most %u fading in and %u fading out; %u came, "
            "%u of them at once with the view (%u new views), %u moved; dropped in "
            "view %u, with their shot %u, beyond the reach %u, after %.0f s %u, past the most %u; no frustum %u; "
            "%zu lamps seen. At most %u given light beside their own, the strongest %.0f cd with it, at a white of "
            "%.4g nits. Found in the picture: at most %u (%u of them unseen copies), by %u scans (at most %u cells "
            "that glow); "
            "%u asked for copies: %u the environment's, %u props, %u of them with copies. "
            "Their grid: at most %u entries, %u lamps in a "
            "cell (%u by their own light, %u by the light beside it), cells up to %.0f cm; the finer one round the "
            "camera at most %u entries, %u lamps in a cell by the light beside it, at least %d cells a side; coarsened "
            "to fit at %u "
            "updates, none at %u (every lamp tested). "
            "Pipelines: local lights %u, their layouts not understood %u.",
            g_probes_lamps ? "at the probes' hits" : "logged only",
            static_cast<unsigned long long>(draws - last_lamp_draws),
            static_cast<unsigned long long>(failed - last_failed), w.updates, w.most_drawn, w.most_kept, w.most_marked,
            w.most_gone, w.most_fading_in, w.most_fading_out, w.came, w.came_at_once, w.new_views, w.moved,
            w.dropped_in_view, w.dropped_shot, w.dropped_far, ff7rt::lamps::Settings{}.keep_seconds, w.dropped_old,
            w.over, w.no_frustum, logged, w.most_lifted, w.strongest, w.white, w.most_found, w.most_copies, w.scans,
            w.most_cells, w.asked, w.environments, w.props, w.with_copies, w.grid_entries, w.grid_most, w.grid_most_own,
            w.grid_most_lifted, w.grid_cell, w.grid_near, w.grid_near_lifted, static_cast<int>(w.grid_near_side),
            w.grid_coarsened, w.grid_none, g_known_local_lights.load(), g_local_light_layouts_unknown.load());
        g_part.Log(reshade::log::level::info, line);
      }
      last_lamp_draws = draws;
      last_failed = failed;
    }
    {
      // The bounce cache's health (probes::Health): the window's frames the GPU finished.
      HealthWindow hw;
      {
        std::lock_guard lock(g_health_mutex);
        hw = g_health_window;
        g_health_window = HealthWindow{};
      }
      if (hw.frames != 0) {
        static uint32_t all_told = 0;
        const double px = hw.pixels > 0 ? static_cast<double>(hw.pixels) : 1.0;
        snprintf(
            line, sizeof(line),
            "Health: %u frames; at the sampled pixels ours %.2f a pixel, %.3fx the white (a frame's most %.2fx); past "
            "16x the white %llu of %llu; the brightest %.0f; cells %.0f a frame, told of a change of light %.1f%% (all "
            "of them "
            "in %u frames), finding one %.1f%%; past 8x their last %llu, not finite %llu, the "
            "brightest %.0f (an update's own %.0f: lamps %.0f; its ray's %.0f); emission past 80 %llu, the brightest "
            "read %.0f; runs of lines %u. The eye: bounced light shown x%.2f (%.2f to %.2f), the place %.2f stops from "
            "the "
            "white, open %.2f.",
            hw.frames, hw.pixel_sum / px, hw.white_sum > 0 ? hw.pixel_sum / hw.white_sum : 0.0, hw.ratio_most,
            static_cast<unsigned long long>(hw.pixels_bright), static_cast<unsigned long long>(hw.pixels),
            hw.pixel_most, static_cast<double>(hw.cells) / hw.frames,
            100.0 * static_cast<double>(hw.told) / std::max<double>(1.0, static_cast<double>(hw.cells)),
            ff7rt::probes::CellsToldFrames() - std::exchange(all_told, ff7rt::probes::CellsToldFrames()),
            100.0 * static_cast<double>(hw.found) / std::max<double>(1.0, static_cast<double>(hw.cells)),
            static_cast<unsigned long long>(hw.cells_jumped), static_cast<unsigned long long>(hw.unfinite),
            hw.cell_most, hw.direct_most, hw.lamps_most, hw.bounced_most,
            static_cast<unsigned long long>(hw.injected_capped), hw.emission_most, hw.runs, hw.eye,
            std::min(hw.eye_least, hw.eye_most), hw.eye_most, hw.eye_sees, hw.eye_open);
        g_part.Log(reshade::log::level::info, line);
      }
    }
    for (const std::string& report : g_manager.Report()) g_part.Log(reshade::log::level::info, report);
    if (g_trace_transfers && !g_dump_folder.empty()) {
      std::vector<mesh_views::Event> events;
      const auto window = g_mesh_registry.Drain(events);
      std::vector<uint8_t> bytes(sizeof(window) + events.size() * sizeof(mesh_views::Event));
      memcpy(bytes.data(), &window, sizeof(window));
      if (!events.empty()) memcpy(bytes.data() + sizeof(window), events.data(), bytes.size() - sizeof(window));
      g_part.Log(reshade::log::level::info, "Mesh transfer window " + std::to_string(window.number) + " events " +
                                                std::to_string(window.count) + " dropped " +
                                                std::to_string(window.dropped));
      g_file_writer.Write(g_dump_folder / ("transfers-" + std::to_string(window.number) + ".muv"), std::move(bytes));
    }
    if (g_lamp_log > 2 && !g_dump_folder.empty()) {
      static int lamps_number = 0;
      std::vector<uint8_t> bytes;
      {
        std::lock_guard lock(g_lamps_mutex);
        bytes.swap(g_lamps_recorded);
      }
      if (!bytes.empty()) {
        snprintf(line, sizeof(line), "%05d.lamps", ++lamps_number);
        g_file_writer.Write(g_dump_folder / line, std::move(bytes));
      }
    }
    // The check's distances, for an image (tools/check_image.py), when a dump folder is set: written by
    // g_file_writer's thread, not this one.
    static int dump_number = 0;
    for (const ff7rt::capture::CheckResult& c : g_manager.TakeChecks()) {
      if (g_dump_folder.empty() || c.image.empty()) continue;
      static_assert(sizeof(c.image[0]) == 4, "the check image's values are 4 bytes");
      const uint32_t header[2] = {c.samples_x, c.samples_y};
      std::vector<uint8_t> bytes(sizeof(header) + 4 * c.image.size());
      memcpy(bytes.data(), header, sizeof(header));
      memcpy(bytes.data() + sizeof(header), c.image.data(), 4 * c.image.size());
      const std::string prefix = g_settings.caster_image ? "caster_" : "check_";
      g_file_writer.Write(g_dump_folder / (prefix + std::to_string(++dump_number) + ".bin"), std::move(bytes));
      g_part.Log(reshade::log::level::info, "Check picture " + prefix + std::to_string(dump_number) +
                                                ".bin: the check of capture frame " + std::to_string(c.frame) + " (" +
                                                std::to_string(c.within) + " within 1%, " + std::to_string(c.farther) +
                                                " farther, " + std::to_string(c.nearer) + " nearer, " +
                                                std::to_string(c.game_hit_ours_missed) + " no hit).");
    }
    if (const uint64_t dropped = g_file_writer.dropped(); dropped != 0) {
      static uint64_t last_dropped = 0;
      if (dropped != last_dropped)
        g_part.Log(reshade::log::level::warning, "Check images dropped (the disk did not keep up): " +
                                                     std::to_string(dropped - last_dropped) + " this window.");
      last_dropped = dropped;
    }
    if (!g_settings.pause_when_off || SceneNeeded()) g_manager.RequestCheck();  // one per active window
    last_restores = g_restores.load();
    last_skip_restore = g_skipped_restore.load();
    last_skip_bindings = g_skipped_bindings.load();
  }
  window_start = now;
  last_frames = frames;
  last_callback_ticks = ticks;
  fit_flips = 0;
}

void Initialize() {
  const fs::path& dir = g_part.folder;
  const auto profile = lighting::ReadProfile(g_part);
  g_active = profile;
  g_requested = profile;
  g_show_debug_state = g_part.ReadIniInt(L"ShowDebugState", 0) != 0;
  g_diagnostics = g_show_debug_state && g_part.ReadIniInt(L"ExperimentalLighting", 0) == 1;
  g_log_seconds = std::max(1, g_part.ReadIniInt(L"LogSeconds", 10));
  g_lamp_log = g_part.ReadIniInt(L"LampLog", 0);
  g_bounce_test = static_cast<uint32_t>(g_part.ReadIniInt(L"BounceTest", 0)) & kBounceTestBits;
  g_scenery_pairs = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"SceneryPairs", 1), 0, 2));
  g_capture_enabled = g_part.ReadIniInt(L"Capture", 1) != 0;
  g_settings.copies_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CopiesMB", 128), 16, 2048));
  g_settings.work_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"WorkMB", 128), 16, 2048));
  g_settings.soup_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"SoupMB", 0), 0, 4000));
  g_settings.blas_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasMB", 0), 0, 4000));
  g_settings.scratch_mb = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"ScratchMB", 128), 16, 2048));
  g_settings.check_step = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CheckStep", 4), 1, 64));
  g_dump_folder = g_part.ReadIniString(L"DumpFolder", L"");
  g_settings.check_image = !g_dump_folder.empty();
  g_settings.survey_every = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"SurveyEvery", 5), 1, 600));
  g_settings.rebuild_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"RebuildFrames", 20), 0, 100000));
  g_settings.max_rebuilding = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"MaxRebuilding", 8), 1, 64));
  g_settings.coarsen_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CoarsenFrames", 1800), 0, 1000000));
  g_settings.stuck_frames = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"StuckFrames", 300), 10, 100000));
  g_settings.blas_builds_per_frame =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasBuildsPerFrame", 64), 1, 100000));
  g_settings.blas_triangles_per_frame =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"BlasTrianglesPerFrame", 1 << 19), 1024, 1 << 28));
  g_settings.mask_slots = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"MaskSlots", 2048), 64, 4096));
  g_settings.albedo_tiles = static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"AlbedoTiles", 4096), 64, 16384));
  g_settings.albedo_sections =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"AlbedoSections", 16384), 64, 65536));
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
  g_settings.frame_scene = true;
  g_settings.character_rebuild_frames =
      static_cast<uint32_t>(std::clamp(g_part.ReadIniInt(L"CharacterRebuildFrames", 64), 1, 100000));
  g_gpu_crash_report = std::clamp(g_part.ReadIniInt(L"GpuCrashReport", 1), 0, 2);
  const auto inspect_mode = g_part.ReadIniInt(L"InspectMeshViews", 0);
  // Mode 10 traces the caster image against the animated lighting scene.
  // Like mode 9 it also needs the wind descriptor snapshots.
  g_settings.caster_image = inspect_mode == 6 || inspect_mode == 10;
  g_inspect_views = inspect_mode != 0 && inspect_mode != 6;
  g_settings.pause_when_off = !g_diagnostics && !g_inspect_views;
  g_settings.owned_uv = inspect_mode == 2;
  g_trace_transfers = inspect_mode == 3;
  g_settings.wind_probe = inspect_mode == 5;
  g_settings.wind_refit = inspect_mode == 12;
  g_settings.wind_shared = inspect_mode == 11 || g_settings.wind_refit;
  g_settings.wind_pose = inspect_mode == 9 || inspect_mode == 10 || g_settings.wind_shared;
  g_settings.wind_map = inspect_mode == 8 || g_settings.wind_pose;
  g_settings.wind_cache = inspect_mode == 7 || g_settings.wind_map;
  g_wind_views = inspect_mode == 4 || g_settings.wind_probe || g_settings.wind_cache;
  g_settings.wind_views = g_wind_views ? &g_mesh_registry : nullptr;
  g_settings.inspect_views = g_inspect_views && !g_settings.wind_views ? &g_mesh_registry : nullptr;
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
  if (g_reflection.Initialize(dll_dirs, std::size(dll_dirs), &g_reflection_error)) {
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
                   (g_capture_enabled ? "on" : "off") + ", survey every " + std::to_string(g_settings.survey_every) +
                   " frames, rebuilds at most every " + std::to_string(g_settings.rebuild_frames) + " frames (" +
                   std::to_string(g_settings.max_rebuilding) + " at a time, a cut only coarser after " +
                   std::to_string(g_settings.coarsen_frames) + " frames), BLAS builds at most " +
                   std::to_string(g_settings.blas_builds_per_frame) + " and " +
                   std::to_string(g_settings.blas_triangles_per_frame) + " triangles a frame; using " +
                   g_reflection.path().string() + ".");
  } else {
    g_capture_enabled = false;  // without reflection no pass is recognized
    g_part.Log(reshade::log::level::error, "No shader reflection, so no capture: " + g_reflection_error);
  }
}

}  // namespace

void SceneOnForOurs() {
  SceneOnForOursImpl();
}

}  // namespace ff7rt::addon

using namespace ff7rt::addon;

// For NPC Motion's Ray Reconstruction (FF7RebirthMods, NpcMotion/src/ray_reconstruction.cpp; docs/plan.md, stage 6,
// "Every effect as NVIDIA intends"): our reflections' specular hit distance this frame, the texture DLSS takes as
// pInSpecularHitDistance (R32_FLOAT, world cm from the primary surface to the reflection's first hit, 65504 at the sky;
// in NON_PIXEL_SHADER_RESOURCE, as DLSS reads its inputs). 1 with the texture and the count of resolves that wrote it
// (the caller takes it while that count moves on), 0 while the RR form's reflections are off: then none is given.
extern "C" __declspec(dllexport) int FF7RT_SpecularHitDistance(void** texture, unsigned long long* stamp) {
  if (texture == nullptr || stamp == nullptr) return 0;
  *texture = nullptr;
  *stamp = 0;
  if (!RrForm(kRrReflections) || !ReflectionsWanted()) return 0;
  uint64_t s = 0;
  ID3D12Resource* hit = ff7rt::reflections::HitDistance(&s);
  if (hit == nullptr) return 0;
  *texture = hit;
  *stamp = s;
  return 1;
}
static_assert(std::is_same_v<decltype(&FF7RT_SpecularHitDistance), ff7r::links::SpecularHitDistanceFn>);

// For NPC Motion, read each present: whether our lighting is on, so that Ray Reconstruction has something to do.
extern "C" __declspec(dllexport) bool FF7RT_LightingWanted() {
  return LightingWanted();
}
static_assert(std::is_same_v<decltype(&FF7RT_LightingWanted), ff7r::links::LightingWantedFn>);

// For NPC Motion's Ray Reconstruction: its screen-space subsurface scattering guide (NVIDIA's DLSS-RR Integration
// Guide, 3.4.12; sss_guide.hpp), the texture DLSS takes as pInScreenSpaceSubsurfaceScatteringGuide (R16_FLOAT, the
// scene colour's size, in NON_PIXEL_SHADER_RESOURCE as DLSS reads its inputs). Asking is what keeps it made: the pass
// runs at the game's subsurface recombine draws that follow a call. 1 with the texture and the count of passes that
// wrote it (the caller takes it only when that count has moved on: a frame without subsurface pixels has no recombine
// draw and no guide), 0 before the first pass and while the guide is switched off.
extern "C" __declspec(dllexport) int FF7RT_SubsurfaceGuide(void** texture, unsigned long long* stamp) {
  if (texture == nullptr || stamp == nullptr) return 0;
  *texture = nullptr;
  *stamp = 0;
  g_sss_asked_at = g_sss_draws.load(std::memory_order_relaxed);
  // (Before ours start, sss_guide is not made, or is being made on their thread: BeginStart.)
  if (!g_sss_guide.load(std::memory_order_relaxed) || !g_ours_live.load(std::memory_order_acquire)) return 0;
  uint64_t s = 0;
  ID3D12Resource* guide = ff7rt::sss_guide::Texture(&s);
  if (guide == nullptr) return 0;
  *texture = guide;
  *stamp = s;
  return 1;
}
static_assert(std::is_same_v<decltype(&FF7RT_SubsurfaceGuide), ff7r::links::SubsurfaceGuideFn>);

// For NPC Motion's Ray Reconstruction, at each evaluation: its guide for what the game blurred before it
// (blur_guide.hpp), made on `list` from `color`, the upscaler's input. Null for a frame without a blur.
extern "C" __declspec(dllexport) void* FF7RT_BlurGuide(void* list, void* color) {
  if (!g_blur_ready.load(std::memory_order_acquire) || !g_blur_guide.load(std::memory_order_relaxed) ||
      !g_ours_live.load(std::memory_order_acquire))
    return nullptr;
  std::string why;
  ID3D12Resource* const guide =
      ff7rt::blur_guide::Make(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(color),
                              g_presents.load(std::memory_order_relaxed), &why);
  if (guide != nullptr) ++g_blur_guides;
  return guide;
}
static_assert(std::is_same_v<decltype(&FF7RT_BlurGuide), ff7r::links::BlurGuideFn>);

// For NPC Motion's Ray Reconstruction, at each evaluation: the colour before the game's motion blur in place of
// `color`, the upscaler's input (motion_blur.hpp), and after it that blur, made of its output. Null, false: a frame
// without one.
extern "C" __declspec(dllexport) void* FF7RT_BeforeMotionBlur(void* list, void* color) {
  if (!g_motion_blur_ready.load(std::memory_order_acquire) || !g_blur_after.load(std::memory_order_relaxed) ||
      !g_ours_live.load(std::memory_order_acquire))
    return nullptr;
  std::string why;
  return ff7rt::motion_blur::Sharp(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(color),
                                   g_presents.load(std::memory_order_relaxed), &why);
}
static_assert(std::is_same_v<decltype(&FF7RT_BeforeMotionBlur), ff7r::links::BeforeMotionBlurFn>);

extern "C" __declspec(dllexport) bool FF7RT_MotionBlur(void* list, void* picture, unsigned width, unsigned height) {
  std::string why;
  if (!ff7rt::motion_blur::Blur(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(picture),
                                width, height, &why)) {
    ++g_blur_skipped;
    std::lock_guard lock(g_sss_mutex);
    g_blur_skip_why = std::move(why);
    return false;
  }
  ++g_motion_blurs;
  return true;
}
static_assert(std::is_same_v<decltype(&FF7RT_MotionBlur), ff7r::links::MotionBlurFn>);

// The finished colour and the scene's depth, for the light of a sky without a sun (shown_sky.hpp).
extern "C" __declspec(dllexport) void FF7RT_SceneShown(void* list, void* color, void* depth, unsigned width,
                                                       unsigned height, float pre_exposure) {
  if (!GiOn() || !g_gi_ready) return;
  auto* const commands = static_cast<ID3D12GraphicsCommandList*>(list);
  if (!ff7rt::shown_sky::ready()) {
    // Made by the list's own device: both are ReShade's here, which takes a heap for one of its own (our other passes'
    // list and device are the game's; with the wrong one of the two the game ended at its title, 2026-12-28).
    static std::atomic<bool> failed{false};
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    if (failed || FAILED(commands->GetDevice(IID_PPV_ARGS(&device)))) return;
    if (std::string error; !ff7rt::shown_sky::Initialize(device.Get(), &error)) {
      failed = true;
      g_part.Log(reshade::log::level::warning, "No light of a sky without a sun: " + error);
      return;
    }
  }
  ff7rt::shown_sky::Record(commands, static_cast<ID3D12Resource*>(color), static_cast<ID3D12Resource*>(depth), width,
                           height, pre_exposure);
}
static_assert(std::is_same_v<decltype(&FF7RT_SceneShown), ff7r::links::SceneShownFn>);

namespace ff7rt::addon {
namespace {

// Where Ray Reconstruction cannot run this session, as known at the load: no NVIDIA graphics driver on this PC (its
// nvapi64.dll in the system folder: a file's presence, nothing loaded under the loader's lock), or NPC Motion's Ray
// Reconstruction off in its settings (in the combined add-on only: its links filled before any part loads and NPC
// Motion loaded before this part, so its setting is final; a separate NPC Motion may decide later). Empty: ours
// wait for it as usual (FollowRayReconstruction). Waiting costs 0.26 ms a frame in ReShade's calls into our
// callbacks; off for the session, nothing (docs/plan.md, stage 8, item 1).
std::string SessionOffWhy() {
  if (!g_require_rr) return {};
  wchar_t system_dir[MAX_PATH];
  if (GetSystemDirectoryW(system_dir, MAX_PATH) != 0 &&
      GetFileAttributesW((fs::path(system_dir) / L"nvapi64.dll").c_str()) == INVALID_FILE_ATTRIBUTES)
    return "No NVIDIA driver detected. Use an NVIDIA RTX card with the NVIDIA driver";
  if (auto& runs = ff7r::links::RayReconstructionRuns(); runs.fn != nullptr) {
    unsigned long long dlss = 0;
    bool wanted = true;
    runs.fn(&dlss, &wanted);
    if (!wanted) return "Set RayReconstruction=-1 in [NpcMotion] and restart the game";
  }
  return {};
}

// Observe the application's copies, including copy-only command lists. Never suppress a command.
static void TraceCopy(command_list* list, mesh_views::Transfer kind, uint64_t src, uint64_t from, uint64_t dst,
                      uint64_t to, uint64_t bytes) {
  auto* data = DataOf(list);
  if (data) g_mesh_registry.Copy(&data->transfers, kind, src, from, dst, to, bytes);
}
bool MeshCopyBuffer(command_list* list, resource src, uint64_t from, resource dst, uint64_t to, uint64_t bytes) {
  TraceCopy(list, mesh_views::Transfer::kRegion, src.handle, from, dst.handle, to, bytes);
  return false;
}
bool MeshCopyResource(command_list* list, resource src, resource dst) {
  TraceCopy(list, mesh_views::Transfer::kWhole, src.handle, 0, dst.handle, 0, UINT64_MAX);
  return false;
}
bool MeshCopyToTexture(command_list* list, resource src, uint64_t from, uint32_t, uint32_t, resource, uint32_t,
                       const subresource_box*) {
  TraceCopy(list, mesh_views::Transfer::kTexture, src.handle, from, 0, 0, 0);
  return false;
}
bool MeshCopyFromTexture(command_list* list, resource, uint32_t, const subresource_box*, resource dst, uint64_t to,
                         uint32_t, uint32_t) {
  TraceCopy(list, mesh_views::Transfer::kTexture, 0, 0, dst.handle, to, 0);
  return false;
}
bool MeshUpload(command_list* list, const void*, resource dst, uint64_t to, uint64_t bytes) {
  TraceCopy(list, mesh_views::Transfer::kUpload, 0, 0, dst.handle, to, bytes);
  return false;
}
bool MeshDeviceUpload(device*, const void*, resource dst, uint64_t to, uint64_t bytes) {
  g_mesh_registry.Copy(nullptr, mesh_views::Transfer::kUpload, 0, 0, dst.handle, to, bytes);
  return false;
}

// Only query GPU addresses at creation. A descriptor can outlive its original resource.
void MeshBufferCreated(device* dev, const resource_desc& desc, const subresource_data*, resource_usage initial,
                       resource r) {
  if (desc.type != resource_type::buffer || !r.handle || dev->get_api() != device_api::d3d12) return;
  const uint64_t address = reinterpret_cast<ID3D12Resource*>(r.handle)->GetGPUVirtualAddress();
  g_mesh_registry.Create(r.handle, desc.buffer.size, address,
                         (desc.flags & resource_flags::sparse_binding) != resource_flags::none, g_trace_transfers,
                         static_cast<uint32_t>(initial));
}
void MeshBufferDestroyed(device*, resource r) {
  g_mesh_registry.Destroy(r.handle);
}
void MeshViewCreated(device*, resource r, resource_usage, const resource_view_desc& desc, resource_view view) {
  if (desc.type == resource_view_type::buffer && view.handle)
    g_mesh_registry.Bind(view.handle, r.handle, static_cast<uint32_t>(desc.format), desc.buffer.offset,
                         desc.buffer.size);
  else g_mesh_registry.Unbind(view.handle);
}
void MeshViewDestroyed(device*, resource_view view) {
  g_mesh_registry.Unbind(view.handle);
}

void Load(HMODULE) {
  Initialize();
  if (const std::string why = SessionOffWhy(); !why.empty()) {
    g_session_off = true;
    SetRrMissingWhy(why);
    g_part.Log(
        reshade::log::level::warning,
        "Ray tracing stays off this session, the game's lighting in its place (nothing of it runs): " + why + ".");
    reshade::register_event<reshade::addon_event::reshade_overlay>(OnReshadeOverlay);  // (ShowState's label)
    return;
  }
  if (g_inspect_views) {
    g_part.Log(reshade::log::level::warning,
               g_settings.wind_views ? "InspectMeshViews active. Wind descriptor inspection with normal UVs."
               : g_settings.owned_uv ? "InspectMeshViews active. Owned UV control at close. Game UV reads disabled."
                                     : "InspectMeshViews active. Environment UVs disabled for diagnostics.");
    reshade::register_event<reshade::addon_event::init_resource>(MeshBufferCreated);
    reshade::register_event<reshade::addon_event::destroy_resource>(MeshBufferDestroyed);
    reshade::register_event<reshade::addon_event::init_resource_view>(MeshViewCreated);
    reshade::register_event<reshade::addon_event::destroy_resource_view>(MeshViewDestroyed);
  }
  if (g_trace_transfers) {
    g_part.Log(reshade::log::level::warning, "Tracing sparse mesh transfers. Game UV reads disabled.");
    reshade::register_event<reshade::addon_event::copy_buffer_region>(MeshCopyBuffer);
    reshade::register_event<reshade::addon_event::copy_resource>(MeshCopyResource);
    reshade::register_event<reshade::addon_event::copy_buffer_to_texture>(MeshCopyToTexture);
    reshade::register_event<reshade::addon_event::copy_texture_to_buffer>(MeshCopyFromTexture);
    reshade::register_event<reshade::addon_event::update_buffer_region_command>(MeshUpload);
    reshade::register_event<reshade::addon_event::update_buffer_region>(MeshDeviceUpload);
  }
  ff7r::Layouts::RegisterEvents();
  reshade::register_event<reshade::addon_event::create_device>(OnCreateDevice);
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::register_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::register_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
  reshade::register_event<reshade::addon_event::init_pipeline>(OnInitPipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(OnDestroyPipeline);
  reshade::register_event<reshade::addon_event::init_command_list>(OnInitCommandList);
  reshade::register_event<reshade::addon_event::destroy_command_list>(OnDestroyCommandList);
  reshade::register_event<reshade::addon_event::reset_command_list>(OnResetCommandList);
  reshade::register_event<reshade::addon_event::close_command_list>(OnCloseCommandList);
  reshade::register_event<reshade::addon_event::execute_command_list>(OnExecuteCommandList);
  reshade::register_event<reshade::addon_event::bind_pipeline>(OnBindPipeline);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(OnBindDescriptorTables);
  reshade::register_event<reshade::addon_event::push_descriptors>(OnPushDescriptors);
  reshade::register_event<reshade::addon_event::push_constants>(OnPushConstants);
  reshade::register_event<reshade::addon_event::dispatch>(OnDispatch);
  reshade::register_event<reshade::addon_event::dispatch_mesh>(OnDispatchMesh);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(OnDrawOrDispatchIndirect);
  reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexed);
  reshade::register_event<reshade::addon_event::draw>(OnDraw);
  reshade::register_event<reshade::addon_event::bind_pipeline_states>(OnBindPipelineStates);
  reshade::register_event<reshade::addon_event::bind_viewports>(OnBindViewports);
  reshade::register_event<reshade::addon_event::bind_scissor_rects>(OnBindScissorRects);
  reshade::register_event<reshade::addon_event::end_render_pass>(OnEndRenderPass);
  reshade::register_event<reshade::addon_event::bind_vertex_buffers>(OnBindVertexBuffers);
  reshade::register_event<reshade::addon_event::bind_index_buffer>(OnBindIndexBuffer);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(
      OnBindRenderTargetsAndDepthStencil);
  reshade::register_event<reshade::addon_event::begin_render_pass>(OnBeginRenderPass);
  reshade::register_event<reshade::addon_event::barrier>(OnBarrier);
  reshade::register_event<reshade::addon_event::present>(OnPresent);
  reshade::register_event<reshade::addon_event::reshade_overlay>(OnReshadeOverlay);
}

void Unload() {
  if (g_session_off) return;  // (its one event goes with the add-on)
  reshade::unregister_event<reshade::addon_event::create_device>(OnCreateDevice);
  reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
  reshade::unregister_event<reshade::addon_event::init_pipeline_layout>(OnInitPipelineLayout);
  reshade::unregister_event<reshade::addon_event::destroy_pipeline_layout>(OnDestroyPipelineLayout);
  if (g_inspect_views) {
    reshade::unregister_event<reshade::addon_event::init_resource>(MeshBufferCreated);
    reshade::unregister_event<reshade::addon_event::destroy_resource>(MeshBufferDestroyed);
    reshade::unregister_event<reshade::addon_event::init_resource_view>(MeshViewCreated);
    reshade::unregister_event<reshade::addon_event::destroy_resource_view>(MeshViewDestroyed);
  }
  if (g_trace_transfers) {
    reshade::unregister_event<reshade::addon_event::copy_buffer_region>(MeshCopyBuffer);
    reshade::unregister_event<reshade::addon_event::copy_resource>(MeshCopyResource);
    reshade::unregister_event<reshade::addon_event::copy_buffer_to_texture>(MeshCopyToTexture);
    reshade::unregister_event<reshade::addon_event::copy_texture_to_buffer>(MeshCopyFromTexture);
    reshade::unregister_event<reshade::addon_event::update_buffer_region_command>(MeshUpload);
    reshade::unregister_event<reshade::addon_event::update_buffer_region>(MeshDeviceUpload);
  }
  ff7r::Layouts::UnregisterEvents();
}

void Unloaded(bool process_ending) {
  if (process_ending) {  // (otherwise the device was destroyed first, and OnDestroyDevice stopped them)
    g_file_writer.Abandon();
    g_frame_capture.Abandon();
  } else {
    UnhookExecuteIndirect();
  }
  if (g_adapter != nullptr) g_adapter->Release();
}

// In the combined add-on, NPC Motion's calls for the specular hit distance and the subsurface guide come here
// directly.
void Link() {
  ff7r::links::LightingWanted().fn = &FF7RT_LightingWanted;
  ff7r::links::SpecularHitDistance().fn = &FF7RT_SpecularHitDistance;
  ff7r::links::SubsurfaceGuide().fn = &FF7RT_SubsurfaceGuide;
  ff7r::links::SceneShown().fn = &FF7RT_SceneShown;
  ff7r::links::BlurGuide().fn = &FF7RT_BlurGuide;
  ff7r::links::BeforeMotionBlur().fn = &FF7RT_BeforeMotionBlur;
  ff7r::links::MotionBlur().fn = &FF7RT_MotionBlur;
}

}  // namespace
}  // namespace ff7rt::addon

constinit const ff7r::PartEntry ff7r::parts::kRayTracing{.part = &g_part,
                                                         .title = "Ray Tracing and Path Tracing",
                                                         .load = ff7rt::addon::Load,
                                                         .unload = ff7rt::addon::Unload,
                                                         .unloaded = ff7rt::addon::Unloaded,
                                                         .overlay = ff7rt::addon::DrawSettings,
                                                         .link = ff7rt::addon::Link};
