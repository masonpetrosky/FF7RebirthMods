// Device lifecycle, frame dispatch and ReShade registration. See docs/map.md for pass ownership.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <cmath>
#include <fstream>
#include <thread>
#include <type_traits>

// Before reshade.hpp (addon_state.hpp): register_addon then takes ReShade's Dear ImGui function table, which the
// on-screen label (addon_overlay.cpp) draws with.
#define ImTextureID ImU64
#include <imgui.h>

#include "addon/addon_bindings.hpp"
#include "addon/addon_runtime.hpp"
#include "addon/device_startup.hpp"
#include "addon/leaf_events.hpp"
#include "atmosphere/shown_sky.hpp"
#include "build_info.h"
#include "capture/native_leaf.hpp"
#include "common/adapter.hpp"
#include "common/addon.hpp"
#include "common/links.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu/file_writer.hpp"
#include "gpu/frame_clock.hpp"
#include "gpu/frame_spikes.hpp"
#include "gpu/gpu_crash.hpp"
#include "reconstruction/blur_guide.hpp"
#include "reconstruction/glare.hpp"
#include "reconstruction/motion_blur.hpp"
#include "reconstruction/sss_guide.hpp"

namespace ff7rt::addon {

namespace {
std::mutex g_rr_missing_mutex;
std::string g_rr_missing_why;  // for the overlay: why it does not run (empty: not known yet)
}  // namespace

std::string RrMissingWhy() {
  std::lock_guard lock(g_rr_missing_mutex);
  return g_rr_missing_why;
}

namespace {

using ff7r::KeyPressed;

RuntimeSettings g_runtime;
FileWriter g_file_writer;

std::string g_gpu_crash_state;                   // for the device line: on, or why not
ff7rt::gpu_crash::Watcher* g_watcher = nullptr;  // never destroyed under the loader lock: stopped with the device

// Keep Ray Reconstruction's subsurface guide available with lighting off. Only
// geometry, acceleration structures and the light passes need a scene.
bool SceneNeeded() {
  return SunOn() || LocalOn() || AoOn() || NeedsProbes();
}
void SceneOnForOursImpl() {
  g_manager.SetSceneOn(SceneNeeded());
  g_manager.SetWantNonCasterProps(NeedsProbes() && g_emissive_reflections.load(std::memory_order_relaxed));
}

void ApplyProfile() {
  lighting::Profile p;
  const auto before = g_profiles.Publish(p);
  if (before == p) return;
  // A preset changes sample counts, not bindings. Keep our direct light armed across
  // Performance/Quality switches to avoid one frame of game lamps.
  if (!before.enabled || !p.enabled || before.mode != p.mode) g_direct_view.store({});
  SceneOnForOursImpl();
  g_part.Log(reshade::log::level::info, "Lighting: " + LightingDescription(p) + ".");
}

// A setting's text as UTF-8 (the capture sequence).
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

std::mutex g_adapter_mutex;
Microsoft::WRL::ComPtr<IDXGIAdapter3> g_adapter;

Microsoft::WRL::ComPtr<IDXGIAdapter3> CurrentAdapter() {
  std::lock_guard lock(g_adapter_mutex);
  return g_adapter;
}

// Before the game makes a device: DRED on, once (its settings hold for the devices made after).
bool OnCreateDevice(device_api api, uint32_t&) {
  if (api != device_api::d3d12 || g_runtime.gpu_crash_report != 2 || !g_gpu_crash_state.empty()) return false;
  std::string error;
  g_gpu_crash_state = ff7rt::gpu_crash::EnableDred(&error) ? "at every operation" : "not available (" + error + ")";
  return false;
}

// A GPU crash report: to the log, and to the DumpFolder when there is one.
void WriteCrashReport(const std::string& dred) {
  const std::string report = dred + g_manager.DecodeCheckpoints();
  g_part.Log(reshade::log::level::error, report);
  ff7r::Background().Flush();  // in the log before the process may end (the game exits on a removed device)
  if (g_runtime.dump_folder.empty()) return;
  std::error_code ec;
  fs::create_directories(g_runtime.dump_folder, ec);
  SYSTEMTIME t;
  GetLocalTime(&t);
  char name[64];
  snprintf(name, sizeof(name), "gpu_crash_%04u%02u%02u_%02u%02u%02u.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
           t.wSecond);
  std::ofstream(g_runtime.dump_folder / name) << report << "\n";
}

DeviceStartup<ID3D12Device> g_startup;
void StartOurs(ID3D12Device* native, std::string& text);

// The device's facts at its start; ours with it only where they need no Ray Reconstruction
// (RequireRayReconstruction=0), else at its first evaluation (BeginStart).
void OnInitDevice(device* dev) {
  if (dev->get_api() != device_api::d3d12) return;
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  if (!g_startup.Attach(native)) return;
  InitWaterPipelines(dev);
  std::string text;
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
  if (SUCCEEDED(native->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5))))
    text += "ray tracing tier " + std::to_string(options5.RaytracingTier / 10) + "." +
            std::to_string(options5.RaytracingTier % 10);
  g_srv_increment = native->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  {
    auto adapter = ff7r::AdapterOf(native);
    std::lock_guard lock(g_adapter_mutex);
    g_adapter = std::move(adapter);
  }
  if (!g_require_rr) {
    g_startup.Begin([&](ID3D12Device* device) { StartOurs(device, text); }, false);
    g_ours_live = true;
  } else {
    text += "; ours start at Ray Reconstruction's first evaluation";
  }
  g_part.Log(reshade::log::level::info, "Device: " + text + ".");
}

// Ours: the capture and its GPU crash watch, our passes' resources, the subsurface guide. `text` gets what started
// and what did not, for the log.
void StartOurs(ID3D12Device* native, std::string& text) {
  if (g_runtime.capture_enabled && !g_manager_ready) {
    std::string error;
    // Resolve a fresh copy for each device. Zero in the configuration always means automatic.
    auto capture = g_runtime.capture;
    const auto budget = ff7rt::capture::ResolveSceneMemory(ff7r::CardMemoryMb(CurrentAdapter().Get()),
                                                           {capture.soup_mb, capture.blas_mb});
    capture.soup_mb = budget.soup_mb;
    capture.blas_mb = budget.blas_mb;
    if (g_manager.Initialize(native, capture, &error)) {
      g_manager_ready = true;
      SceneOnForOurs();
      if (g_runtime.capture.frame_scene) {
        g_manager.SetWantNonCasterSkinned(true);  // build 42: every face in the scene (session 76)
        g_manager.SetNonCasterSkinnedCast(g_face_shadows.load(std::memory_order_relaxed));  // build 43
        std::string pass_error;
        if (!g_screen.Initialize(native, &pass_error)) text += "; our sun and AO passes not available: " + pass_error;
      }
      if (g_runtime.gpu_crash_report == 1) {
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
      text += "; capture ready (copies " + std::to_string(g_runtime.capture.copies_mb) + " MB, soup " +
              std::to_string(capture.soup_mb) + " MB and its UVs " + std::to_string(capture.soup_mb / 3) +
              " MB, BLASes " + std::to_string(capture.blas_mb) + " MB, albedo tiles " +
              std::to_string(g_runtime.capture.albedo_tiles) + ", section albedo slots " +
              std::to_string(g_runtime.capture.albedo_sections) + ")";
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
  g_startup.Begin([](ID3D12Device* device) {
    const uint64_t began = Now();
    std::string text;
    StartOurs(device, text);
    char took[96];
    snprintf(took, sizeof(took), "Started at Ray Reconstruction's first evaluation (%.0f ms, a thread of ours)",
             1e3 * static_cast<double>(Now() - began) / Frequency());
    g_part.Log(reshade::log::level::info, took + text + ".");
  });
}

void OnDestroyDevice(device* dev) {
  auto* native = reinterpret_cast<ID3D12Device*>(dev->get_native());
  g_startup.Stop(native, [dev](bool started) {
    {
      std::lock_guard lock(g_adapter_mutex);
      g_adapter.Reset();
    }
    ShutdownWaterPipelines(dev);
    g_frame_capture.Shutdown();
    if (!started) {
      g_file_writer.Stop();
      return;
    }
    g_ours_live = false;
    if (g_watcher != nullptr) {
      g_watcher->Stop();
      delete g_watcher;
      g_watcher = nullptr;
    }
    g_water_ready = false;
    ff7rt::water::Shutdown();
    ResetIndirectHistory();
    g_manager_ready = false;
    g_screen.Shutdown();
    g_manager.Shutdown();
    ResetDrawCasters();
    ff7rt::survey::Shutdown();
    g_gi_ready = false;
    g_level_shadow_ready = false;
    g_activity.Reset();
    ResetLightPasses();
    ResetPassIssues();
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
    g_fit_ready = false;
    ff7rt::scene_fit::Shutdown();
    g_sss_ready = false;
    ff7rt::sss_guide::Shutdown();
    g_blur_ready = false;
    ff7rt::blur_guide::Shutdown();
    g_motion_blur_ready = false;
    ff7rt::motion_blur::Shutdown();
    ff7rt::glare::Shutdown();
    g_file_writer.Stop();
  });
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
  g_profiles.Toggle();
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
      if (!g_startup.Ready()) {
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
  if (!g_activity.Rendered(frame)) return;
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
      const fs::path folder = !folder_text.empty() ? fs::path(folder_text) : g_runtime.dump_folder;
      const std::string seq = ReadIniUtf8(L"CaptureSequence");
      ff7rt::frame_capture::Callbacks cb;
      cb.snapshot = CaptureSnapshot;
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

void ApplyKeys() {
  // The keys first: the manager plans the next frame's work at the present.
  ToggleKeyAtPresent();
  static bool sun_key_down = false, local_key_down = false, ao_key_down = false, gi_key_down = false;
  auto before_keys = g_profiles.Requested();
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
  if (p != before_keys) g_profiles.Request(before_keys, p);
  CaptureKeyAtPresent();
  ApplyProfile();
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
  static FrameSpikes frame_spikes;
  RecordFrameSpikes(frame_spikes);
  ff7rt::direct_light::Tick();
  ff7rt::reflections::Tick();
  ff7rt::water::Tick();
  if (g_runtime.capture.native_vegetation) {
    auto read = ff7r::links::SceneryCutoff().fn;
    leaf::cutoff.store(read ? read() : 0.0f);
  }
  ff7rt::probes::Tick();
  ApplyKeys();
  {
    const Timer timer(kCbPresent);
    if (g_manager_ready) {
      float direction[3] = {};
      if (g_runtime.capture.caster_image || g_runtime.capture.vegetation_image) {
        const auto latest_sun = g_activity.Sun();
        if (latest_sun.seen &&
            g_presents.load(std::memory_order_relaxed) - latest_sun.last_present <= lighting::kPresentsLately)
          memcpy(direction, latest_sun.to_sun, sizeof(direction));
      }
      g_manager.AtPresent(direction);
      // One log window per second can alias the palm's two-second sway.
      // Request extra samples only while filming at the normal grid or coarser.
      if (g_runtime.capture.caster_image && g_runtime.capture.wind_pose && g_runtime.capture.check_image &&
          g_runtime.capture.check_step >= 4 && g_runtime.log_seconds == 1 && g_frame_capture.Active() &&
          frame % 12 == 0)
        g_manager.RequestCheck();
    }
  }
  ReportFrame(shown, frame_spikes, g_runtime, g_file_writer, CurrentAdapter().Get(), SceneNeeded());
}

}  // namespace

void SceneOnForOurs() {
  SceneOnForOursImpl();
}

bool LightingStarting() {
  return g_startup.Starting();
}
}  // namespace ff7rt::addon

using namespace ff7rt::addon;

// For NPC Motion's Ray Reconstruction (FF7RebirthMods, NpcMotion/src/ray_reconstruction.cpp; docs/plan.md, stage 6,
// "Every effect as NVIDIA intends"): our reflections' specular hit distance this frame, the texture DLSS takes as
// pInSpecularHitDistance (R32_FLOAT, world cm from the primary surface to the reflection's first hit, 65504 at the sky;
// in NON_PIXEL_SHADER_RESOURCE, as DLSS reads its inputs). 1 with the texture and the count of resolves that wrote it
// (the caller takes it while that count moves on), 0 while the RR form's reflections are off: then none is given.
static int ExportHitDistance(void** texture, unsigned long long* stamp, bool acquire) {
  if (texture == nullptr || stamp == nullptr) return 0;
  *texture = nullptr;
  *stamp = 0;
  if (!RrForm(kRrReflections) || !ReflectionsWanted()) return 0;
  uint64_t s = 0;
  ID3D12Resource* hit = ff7rt::reflections::ExportHit(&s, acquire);
  if (hit == nullptr) return 0;
  *texture = hit;
  *stamp = s;
  return 1;
}
extern "C" __declspec(dllexport) int FF7RT_SpecularHitDistance(void** texture, unsigned long long* stamp) {
  return ExportHitDistance(texture, stamp, false);
}
extern "C" __declspec(dllexport) int FF7RT_AcquireHitDistance(void** texture, unsigned long long* stamp) {
  return ExportHitDistance(texture, stamp, true);
}
static_assert(std::is_same_v<decltype(&FF7RT_AcquireHitDistance), ff7r::links::AcquireHitDistanceFn>);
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
static int ExportSubsurfaceGuide(void** texture, unsigned long long* stamp, ff7r::gpu::TextureAccess access) {
  if (texture == nullptr || stamp == nullptr) return 0;
  *texture = nullptr;
  *stamp = 0;
  RequestSubsurface();
  // (Before ours start, sss_guide is not made, or is being made on their thread: BeginStart.)
  if (!g_sss_guide.load(std::memory_order_relaxed) || !g_ours_live.load(std::memory_order_acquire)) return 0;
  uint64_t s = 0;
  ID3D12Resource* guide = ff7rt::sss_guide::Texture(&s, access);
  if (guide == nullptr) return 0;
  *texture = guide;
  *stamp = s;
  return 1;
}
extern "C" __declspec(dllexport) int FF7RT_SubsurfaceGuide(void** texture, unsigned long long* stamp) {
  return ExportSubsurfaceGuide(texture, stamp, ff7r::gpu::TextureAccess::kLegacy);
}
extern "C" __declspec(dllexport) int FF7RT_AcquireSubsurfaceGuide(void** texture, unsigned long long* stamp) {
  return ExportSubsurfaceGuide(texture, stamp, ff7r::gpu::TextureAccess::kAcquire);
}
static_assert(std::is_same_v<decltype(&FF7RT_AcquireSubsurfaceGuide), ff7r::links::AcquireSubsurfaceGuideFn>);
static_assert(std::is_same_v<decltype(&FF7RT_SubsurfaceGuide), ff7r::links::SubsurfaceGuideFn>);

// For NPC Motion's Ray Reconstruction, at each evaluation: its guide for what the game blurred before it
// (blur_guide.hpp), made on `list` from `color`, the upscaler's input. Null for a frame without a blur.
static void* ExportBlurGuide(void* list, void* color, ff7r::gpu::TextureAccess access) {
  if (!g_blur_ready.load(std::memory_order_acquire) || !g_blur_guide.load(std::memory_order_relaxed) ||
      !g_ours_live.load(std::memory_order_acquire))
    return nullptr;
  std::string why;
  ID3D12Resource* const guide =
      ff7rt::blur_guide::Make(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(color),
                              g_presents.load(std::memory_order_relaxed), &why, access);
  if (guide != nullptr) ++g_blur_guides;
  return guide;
}
extern "C" __declspec(dllexport) void* FF7RT_BlurGuide(void* list, void* color) {
  return ExportBlurGuide(list, color, ff7r::gpu::TextureAccess::kLegacy);
}
extern "C" __declspec(dllexport) void* FF7RT_AcquireBlurGuide(void* list, void* color) {
  return ExportBlurGuide(list, color, ff7r::gpu::TextureAccess::kAcquire);
}
static_assert(std::is_same_v<decltype(&FF7RT_AcquireBlurGuide), ff7r::links::AcquireBlurGuideFn>);
static_assert(std::is_same_v<decltype(&FF7RT_BlurGuide), ff7r::links::BlurGuideFn>);

// For NPC Motion's Ray Reconstruction, at each evaluation: the colour before the game's motion blur in place of
// `color`, the upscaler's input (motion_blur.hpp), and after it that blur, made of its output. Null, false: a frame
// without one.
static void* ExportBeforeMotionBlur(void* list, void* color, ff7r::gpu::TextureAccess access) {
  if (!g_motion_blur_ready.load(std::memory_order_acquire) || !g_blur_after.load(std::memory_order_relaxed) ||
      !g_ours_live.load(std::memory_order_acquire))
    return nullptr;
  std::string why;
  return ff7rt::motion_blur::Sharp(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(color),
                                   g_presents.load(std::memory_order_relaxed), &why, access);
}
extern "C" __declspec(dllexport) void* FF7RT_BeforeMotionBlur(void* list, void* color) {
  return ExportBeforeMotionBlur(list, color, ff7r::gpu::TextureAccess::kLegacy);
}
extern "C" __declspec(dllexport) void* FF7RT_AcquireBeforeMotionBlur(void* list, void* color) {
  return ExportBeforeMotionBlur(list, color, ff7r::gpu::TextureAccess::kAcquire);
}
static_assert(std::is_same_v<decltype(&FF7RT_AcquireBeforeMotionBlur), ff7r::links::AcquireBeforeMotionBlurFn>);
static_assert(std::is_same_v<decltype(&FF7RT_BeforeMotionBlur), ff7r::links::BeforeMotionBlurFn>);

extern "C" __declspec(dllexport) bool FF7RT_MotionBlur(void* list, void* picture, unsigned width, unsigned height) {
  std::string why;
  if (!ff7rt::motion_blur::Blur(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(picture),
                                width, height, &why)) {
    ++g_blur_skipped;
    NoteIssue(PassIssue::Blur, std::move(why));
    return false;
  }
  ++g_motion_blurs;
  return true;
}
static_assert(std::is_same_v<decltype(&FF7RT_MotionBlur), ff7r::links::MotionBlurFn>);

extern "C" __declspec(dllexport) void FF7RT_ReconstructedGlare(void* list, void* picture, unsigned width,
                                                               unsigned height) {
  if (!GiOn() || !g_gi_ready) return;
  std::string error;
  ff7rt::glare::Prepare(static_cast<ID3D12GraphicsCommandList*>(list), static_cast<ID3D12Resource*>(picture), width,
                        height, g_presents.load(std::memory_order_relaxed), &error);
  if (!error.empty()) g_part.Log(reshade::log::level::warning, "Using the game's original glare input. " + error);
}
static_assert(std::is_same_v<decltype(&FF7RT_ReconstructedGlare), ff7r::links::ReconstructedGlareFn>);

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
  g_runtime.Initialize();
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
               g_runtime.capture.wind_views ? "InspectMeshViews active. Wind descriptor inspection with normal UVs."
               : g_runtime.capture.owned_uv
                   ? "InspectMeshViews active. Owned UV control at close. Game UV reads disabled."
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
  if (g_runtime.capture.native_vegetation) {
    reshade::register_event<reshade::addon_event::init_device>(ff7rt::leaf::Mirror::Attach);
    reshade::register_event<reshade::addon_event::destroy_device>(ff7rt::leaf::Mirror::Detach);
    reshade::register_event<reshade::addon_event::update_descriptor_tables>(ff7rt::leaf::Mirror::Writes);
    reshade::register_event<reshade::addon_event::copy_descriptor_tables>(ff7rt::leaf::Mirror::Copies);
  }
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
  reshade::register_event<reshade::addon_event::finish_execute_command_list>(OnFinishExecuteCommandList);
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
  if (g_runtime.capture.native_vegetation) {
    reshade::unregister_event<reshade::addon_event::init_device>(ff7rt::leaf::Mirror::Attach);
    reshade::unregister_event<reshade::addon_event::destroy_device>(ff7rt::leaf::Mirror::Detach);
    reshade::unregister_event<reshade::addon_event::update_descriptor_tables>(ff7rt::leaf::Mirror::Writes);
    reshade::unregister_event<reshade::addon_event::copy_descriptor_tables>(ff7rt::leaf::Mirror::Copies);
  }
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
    g_startup.Abandon();
    g_file_writer.Abandon();
    g_frame_capture.Abandon();
  } else {
    UnhookExecuteIndirect();
  }
  g_adapter.Reset();
}

// In the combined add-on, NPC Motion's calls for the specular hit distance and the subsurface guide come here
// directly.
void Link() {
  ff7r::links::LightingWanted().fn = &FF7RT_LightingWanted;
  ff7r::links::AcquireHitDistance().fn = &FF7RT_AcquireHitDistance;
  ff7r::links::SpecularHitDistance().fn = &FF7RT_SpecularHitDistance;
  ff7r::links::SubsurfaceGuide().fn = &FF7RT_SubsurfaceGuide;
  ff7r::links::AcquireSubsurfaceGuide().fn = &FF7RT_AcquireSubsurfaceGuide;
  ff7r::links::SceneShown().fn = &FF7RT_SceneShown;
  ff7r::links::BlurGuide().fn = &FF7RT_BlurGuide;
  ff7r::links::AcquireBlurGuide().fn = &FF7RT_AcquireBlurGuide;
  ff7r::links::BeforeMotionBlur().fn = &FF7RT_BeforeMotionBlur;
  ff7r::links::AcquireBeforeMotionBlur().fn = &FF7RT_AcquireBeforeMotionBlur;
  ff7r::links::MotionBlur().fn = &FF7RT_MotionBlur;
  ff7r::links::ReconstructedGlare().fn = &FF7RT_ReconstructedGlare;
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
