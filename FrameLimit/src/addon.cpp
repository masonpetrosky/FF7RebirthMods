// FF7 Rebirth Frame Limit
// ReShade add-on that replaces FINAL FANTASY VII REBIRTH's frame-rate limit, which counts rendered frames only, with a
// limit on the frames the display shows, the ones frame generation makes included.
//
// The game's frame-rate option (30, 60, 90 or 120 fps; it has no unlimited entry) sets t.MaxFPS to the option x 0.999,
// 119.88 for 120. Each game frame, Unreal's UEngine::UpdateTimeAndHandleMaxTickRate first asks the tick-rate handlers,
// of which the game has one, NVIDIA Streamline's: it runs Reflex's sleep, gives Reflex no frame limit and leaves the
// limit to the engine, which then waits until 1 / t.MaxFPS has passed since the frame before. The limit therefore
// counts rendered frames: with DLSS Frame Generation the 120 option lets the display show 240 frames a second, with
// NVIDIA's 3x or 4x override 360 or 480.
//
// The add-on points the engine's one read of t.MaxFPS (in UEngine::GetMaxTickRate) at a value of its own: Limit divided
// by the number of frames the display shows per rendered frame. It counts that: generated frames pass through ReShade's
// swap chain, so its present event sees every shown frame, and a small routine in the Streamline handler's vtable
// counts the engine's calls, one per game frame. Everything else that reads t.MaxFPS, the options menu included, still
// sees the game's own value. While the game's own VSync is on and frame generation off, the game also sets
// rhi.SyncInterval to refresh rate / option (2 for 120 fps at 240 Hz), which limits the frame rate as well; the add-on
// lowers it to 1 while its limit is on, so VSync waits for one refresh, not two.
//
// NVIDIA Reflex: the game sends Reflex's latency markers whenever Reflex is available, but gives it Low Latency mode
// only while DLSS frame generation is on (the mode comes from the same check that gates frame generation's own work).
// The add-on sends that one call to a routine of its own (game_code.hpp, ReflexSwitch), which answers true while Reflex
// is to stay on and asks the game's check otherwise, so frame generation itself is left alone. SPDX-License-Identifier:
// MIT

#include <windows.h>
#include <unknwn.h>

#define ImTextureID ImU64
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <reshade.hpp>
#include <string>

#include "adaptive_fg.hpp"
#include "common/addon.hpp"
#include "common/key_name.hpp"
#include "common/links.hpp"
#include "dynamic_fg.hpp"
#include "game_code.hpp"

using namespace reshade::api;
namespace code = framelimit::game_code;

namespace {

constexpr const char kHandlerClass[] = ".?AVFStreamlineMaxTickRateHandler@@";

// Settings (FF7RebirthFrameLimit.ini, section [FrameLimit]).
int g_limit = -1;      // shown frames per second; 0 = no limit; below 0 = 3 below the display's refresh rate
int g_test_limit = 0;  // a second limit the toggle key also switches to; 0 = none
int g_toggle_key = 0;  // virtual-key code, 0 = none
bool g_log_stats = false;
enum Generation { kGame, kNvidia, kAdaptive };
int g_dynamic = kGame, g_weight = 25;
bool g_dynamic_sync = false;
int g_target = 0, g_dynamic_status = 0;
int g_maximum = 0, g_applied = 0;
framelimit::AdaptiveFg g_adaptive;
bool g_sync_supported = false;
bool g_reflex_setting = true;  // Reflex in the ini: 1 = NVIDIA Reflex on also without frame generation
int g_reflex_key = 0;          // virtual-key code that switches that for the session, 0 = none

// Which limit applies: the game's own frame-rate option, Limit, or TestLimit.
enum class Mode { game, limit, test };
std::atomic<Mode> g_mode{Mode::limit};

// What was found in the game's executable.
code::Image g_image;
float* const* g_max_fps = nullptr;      // t.MaxFPS: the pointer to its values (game thread, render thread)
int32_t* const* g_frame_gen = nullptr;  // r.FrameGeneration.Method: 0 = off
int32_t* const* g_sync = nullptr;       // rhi.SyncInterval
uint8_t* g_limiter_load = nullptr;      // the engine limiter's load of t.MaxFPS, pointed at g_value
int32_t g_limiter_disp = 0;             // its own displacement
code::LimitValue g_value;               // what the engine waits for
void** g_handler_slot = nullptr;        // FStreamlineMaxTickRateHandler::HandleMaxTickRate, counted by g_frames
void* g_handler_function = nullptr;     // the game's function in that slot
code::CallCounter g_frames;
code::ReflexSite g_reflex_site;    // Reflex's mode: the call in HandleMaxTickRate and the game's check
code::ReflexSwitch g_reflex;       // where that call goes instead
uint8_t* g_reflex_call = nullptr;  // the call, while redirected
int32_t g_reflex_disp = 0;         // its own displacement
std::string g_reflex_status = "not set up";
bool g_active = false;  // the engine's limiter reads g_value
std::string g_status;   // what happened at startup, for the overlay

// Measured and applied while presenting. g_mutex guards everything below.
std::mutex g_mutex;
std::atomic<uint64_t> g_presents{0};
int64_t g_qpf = 1;
int64_t g_window_start = 0;  // the current measuring window (a quarter second)
uint64_t g_window_presents = 0, g_window_frames = 0;
int g_per_frame = 1;     // shown frames per rendered frame, as the limit uses it
bool g_counted = false;  // g_per_frame was counted (not taken from the frame generation setting)
int g_pending = 0, g_pending_windows = 0;
double g_shown_fps = 0.0, g_rendered_fps = 0.0;
float g_game_value = -1.0f;  // the game's own t.MaxFPS, as last seen
float g_rendered_limit = 0.0f;
int g_refresh = 0;  // Hz of the display the game window is on
HMONITOR g_monitor = nullptr;
int64_t g_monitor_checked = 0, g_refresh_queried = 0;
int32_t g_game_sync = -1;  // rhi.SyncInterval the game had set before the add-on lowered it to 1; -1 = not lowered
int64_t g_stats_logged = 0;
bool g_toggle_down = false;
bool g_reflex_down = false;

using ff7r::KeyPressed;
ff7r::Part g_part("FrameLimit");  // its log lines and settings

std::string Format(const char* format, ...) {
  char text[1024];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof(text), format, args);
  va_end(args);
  return text;
}

int64_t Qpc() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

// ---------------------------------------------------------------------------------------------
// The limit

// The refresh rate of a display (whole Hz), 0 if unknown.
int RefreshRate(HMONITOR monitor) {
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info))) return 0;
  DEVMODEW mode{};
  mode.dmSize = sizeof(mode);
  if (!EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode)) return 0;
  return mode.dmDisplayFrequency > 1 ? static_cast<int>(mode.dmDisplayFrequency) : 0;
}

// Which display the game is on, checked once a second; its refresh rate is asked for when the window moves to another
// display, and every 30 s while a limit follows it (a mode change), since asking the driver takes time.
void UpdateRefreshRate(HWND window, int64_t now) {
  if (now - g_monitor_checked < g_qpf) return;
  g_monitor_checked = now;
  const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
  const bool follows = g_limit < 0 || g_dynamic;
  if (monitor == g_monitor && !(follows && now - g_refresh_queried > (g_dynamic ? 3 : 30) * g_qpf)) return;
  const int refresh = RefreshRate(monitor);
  if (refresh != g_refresh) g_part.Log(reshade::log::level::info, Format("The game's display runs at %d Hz.", refresh));
  g_monitor = monitor;
  g_refresh = refresh;
  g_refresh_queried = now;
}

// The ini's Limit in words.
std::string LimitSetting() {
  if (g_limit < 0) return "3 below the display's refresh rate";
  if (g_limit == 0) return "none";
  return std::to_string(g_limit) + " shown frames per second";
}

// The shown frames per second a mode allows, 0 = no limit.
int ShownLimit(Mode mode) {
  const int limit = mode == Mode::test ? g_test_limit : g_limit;
  if (limit >= 0) return limit;
  return g_refresh > 3 ? g_refresh - 3 : 0;
}

std::string ShownLimitText(Mode mode) {
  const int shown = ShownLimit(mode);
  if (shown == 0)
    return mode == Mode::limit && g_limit < 0 ? "no limit (the display's refresh rate is unknown)" : "no limit";
  std::string text = std::to_string(shown) + " shown frames per second";
  if (mode == Mode::limit && g_limit < 0) text += " (" + std::to_string(g_refresh) + " Hz display, minus 3)";
  return text;
}

int32_t ReadInt(int32_t* const* variable) {
  if (variable == nullptr || *variable == nullptr) return -1;
  return std::atomic_ref<int32_t>((*variable)[0]).load(std::memory_order_relaxed);
}

float GameValue() {
  if (*g_max_fps == nullptr) return 0.0f;
  return std::atomic_ref<float>((*g_max_fps)[0]).load(std::memory_order_relaxed);
}

void WriteInt(int32_t* const* variable, int32_t value) {
  std::atomic_ref<int32_t>((*variable)[0]).store(value, std::memory_order_relaxed);
  std::atomic_ref<int32_t>((*variable)[1]).store(value, std::memory_order_relaxed);
}

// While the add-on's limit is on, a VSync interval of more than one refresh (the game's own limit with VSync)
// becomes 1.
void ApplySyncInterval(bool ours, bool dynamic_sync) {
  if (g_sync == nullptr || *g_sync == nullptr) return;
  const int32_t now = ReadInt(g_sync);
  if (dynamic_sync && now == 0) {
    g_game_sync = now;
    WriteInt(g_sync, 1);
    g_part.Log(reshade::log::level::info, "Dynamic FG requested VSync.");
  } else if (ours && now > 1) {
    g_part.Log(reshade::log::level::info,
               Format("rhi.SyncInterval: the game's %d (VSync every %d refreshes) lowered to 1 while "
                      "the limit is on.",
                      now, now));
    g_game_sync = now;
    WriteInt(g_sync, 1);
  } else if ((!ours && g_game_sync > 1) || (!dynamic_sync && g_game_sync == 0)) {
    if (now == 1) {
      WriteInt(g_sync, g_game_sync);
      g_part.Log(reshade::log::level::info, Format("rhi.SyncInterval: back to the game's %d.", g_game_sync));
    }
    g_game_sync = -1;
  }
}

void Apply() {
  const float game = GameValue();
  if (game != g_game_value) {
    g_game_value = game;
    g_part.Log(reshade::log::level::info, Format("The game's frame-rate limit (t.MaxFPS): %.2f.", game));
  }
  const Mode mode = g_mode.load();
  const int limit = ShownLimit(mode);
  const bool update = g_target > 0;
  const int next = g_dynamic == kAdaptive && mode != Mode::game
                       ? framelimit::AdaptiveCeiling(g_refresh, limit)
                       : framelimit::DynamicTarget(g_dynamic == kNvidia && mode != Mode::game, g_refresh, limit);
  if (g_target != next || g_dynamic != kAdaptive || g_dynamic_status <= 0) g_adaptive = {};
  g_target = next;
  auto& fg = ff7r::links::DynamicFg();
  auto& adaptive = ff7r::links::AdaptiveFg();
  if (g_target || update || g_dynamic_status > 0) {
    if (g_dynamic == kAdaptive && g_target && g_frames.count && adaptive.Find() == ff7r::links::Found::kYes) {
      g_dynamic_status = adaptive.fn(g_target, g_adaptive.multiplier, &g_maximum, &g_applied, &g_sync_supported);
    } else {
      g_applied = g_maximum = 0;
      const int request = g_dynamic == kAdaptive ? 0 : g_target;
      g_dynamic_status =
          fg.Find() == ff7r::links::Found::kYes ? fg.fn(request, &g_sync_supported) : ff7r::links::kFgUnavailable;
      if (!request && g_target) g_dynamic_status = ff7r::links::kFgUnavailable;
    }
  }
  float rendered = game;
  if (mode != Mode::game) {
    const int shown = g_dynamic_status > 0 ? 0 : limit;
    rendered = shown > 0 ? static_cast<float>(shown) / static_cast<float>(g_per_frame) : 0.0f;
  }
  if (rendered != g_value.Get()) g_value.Set(rendered);
  g_rendered_limit = rendered;
  ApplySyncInterval(mode != Mode::game, g_dynamic_sync && g_sync_supported && g_dynamic_status > 0);
}

void SampleAdaptive(swapchain* chain);

// Counts presents and game frames over the last quarter second: the shown frames per rendered frame are the nearest
// whole number of presents per game frame (1 to 6), taken when two windows in a row agree. Without counted game frames
// (no Streamline handler) they come from the frame generation setting: 2 when it is on.
void Measure(int64_t now, swapchain* chain) {
  const uint64_t presents = g_presents.load(std::memory_order_relaxed);
  const uint64_t frames = g_frames.count != nullptr ? g_frames.Count() : 0;
  const double seconds = static_cast<double>(now - g_window_start) / static_cast<double>(g_qpf);
  const uint64_t dp = presents - g_window_presents, df = frames - g_window_frames;
  const bool first = g_window_start == 0;
  g_window_start = now;
  g_window_presents = presents;
  g_window_frames = frames;
  if (first || seconds > 2.0) {
    g_adaptive = {};
    return;
  }
  g_shown_fps = static_cast<double>(dp) / seconds;
  g_rendered_fps = static_cast<double>(df) / seconds;

  if (g_dynamic == kAdaptive && g_dynamic_status > 0 && g_applied == g_adaptive.multiplier) {
    if (df < 4 || seconds > .5) g_adaptive.CancelVote();
    else SampleAdaptive(chain);
  }

  int candidate;
  bool counted;
  if (df >= 4) {
    candidate = framelimit::Multiplier(static_cast<double>(dp), static_cast<double>(df));
    counted = true;
  } else if (df == 0 && dp >= 4) {
    candidate = ReadInt(g_frame_gen) > 0 ? 2 : 1;
    counted = false;
  } else {
    return;  // too few frames to tell
  }
  if (candidate == g_per_frame) {
    g_pending_windows = 0;
    g_counted = counted;
    return;
  }
  if (candidate != g_pending) g_pending = candidate, g_pending_windows = 0;
  if (++g_pending_windows < 2) return;
  g_per_frame = candidate;
  g_counted = counted;
  g_pending_windows = 0;
  const int shown = ShownLimit(g_mode.load() == Mode::test ? Mode::test : Mode::limit);
  g_part.Log(reshade::log::level::info,
             Format("%d shown frame%s per rendered frame (%s)%s.", candidate, candidate == 1 ? "" : "s",
                    counted ? "counted" : "from the frame generation setting",
                    g_dynamic_status > 0 ? " with Dynamic FG"
                    : shown > 0          ? Format(": rendered frames limited to %.2f per second for %d shown",
                                                  float(shown) / candidate, shown)
                                               .c_str()
                                         : ""));
}

std::string ReflexNow();  // below, with the rest of Reflex
std::string DriverText();

void LogStats(int64_t now) {
  if (!g_log_stats || now - g_stats_logged < 5 * g_qpf) return;
  g_stats_logged = now;
  const Mode mode = g_mode.load();
  g_part.Log(
      reshade::log::level::info,
      Format("Shown %.1f fps, rendered %.1f fps, %d per rendered frame (%s); limit: %s, rendered %.2f; the game's "
             "t.MaxFPS %.2f; rhi.SyncInterval %d; r.FrameGeneration.Method %d; Reflex %s; driver: %s.",
             g_shown_fps, g_rendered_fps, g_per_frame, g_counted ? "counted" : "setting",
             g_dynamic_status > 0 && g_applied > 0
                 ? Format("Adaptive FG %dx, Reflex %d", g_applied, g_dynamic_status).c_str()
             : g_dynamic_status > 0
                 ? Format("Dynamic FG %d, Reflex %d", ff7r::links::GenerationTarget(g_dynamic_status), g_dynamic_status)
                       .c_str()
             : mode == Mode::game ? "the game's"
                                  : ShownLimitText(mode).c_str(),
             g_rendered_limit, g_game_value, ReadInt(g_sync), ReadInt(g_frame_gen), ReflexNow().c_str(),
             DriverText().c_str()));
}

// ---------------------------------------------------------------------------------------------
// NVIDIA Reflex

bool Flag(const uint8_t* flag) {
  return flag != nullptr && std::atomic_ref<uint8_t>(*const_cast<uint8_t*>(flag)).load() != 0;
}

// What Reflex runs as now: the game gives it Low Latency only while DLSS frame generation is available and on.
std::string ReflexNow() {
  if (g_reflex_call == nullptr) return g_reflex_status;
  if (!Flag(g_reflex_site.available)) return "not available (needs an NVIDIA GPU and driver with Reflex)";
  if (g_reflex.Get()) return "on (kept on by the add-on)";
  return Flag(g_reflex_site.enabled) ? "on (frame generation is on)"
                                     : "off (the game's: on only with frame generation)";
}

// What NVIDIA's driver reports for the game's device, asked once a second: NvAPI_D3D_GetSleepStatus
// (NV_GET_SLEEP_STATUS_PARAMS_V1; IDs from NVIDIA's nvapi_interface.h). -1 = not known.
struct SleepStatus {
  uint32_t version;
  uint8_t low_latency_mode;  // Reflex's low latency mode is on
  uint8_t fullscreen_vrr;    // G-SYNC (variable refresh) is active for the game's window
  uint8_t panel_vsync_on;    // V-Sync is forced on in NVIDIA's control panel or app
  uint8_t reserved[126];
};
static_assert(sizeof(SleepStatus) == 136);
using NvQueryInterface = void*(__cdecl*)(uint32_t);
using NvInitialize = int(__cdecl*)();
using NvGetSleepStatus = int(__cdecl*)(IUnknown*, SleepStatus*);
NvGetSleepStatus g_get_sleep_status = nullptr;
// NV_LATENCY_RESULT_PARAMS_V1 from nvapi.h, latest completed report last.
struct Latency {
  uint32_t version;
  struct Report {
    uint64_t id, timestamps[13];
    uint32_t busy_us, frame_us;
    uint64_t camera;
    uint32_t copy_us, ai_us;
    uint8_t reserved[104];
  } frames[64];
  uint8_t reserved[32];
};
static_assert(sizeof(Latency) == 15400 && offsetof(Latency::Report, busy_us) == 112);
using NvGetLatency = int(__cdecl*)(IUnknown*, Latency*);
NvGetLatency g_get_latency = nullptr;
bool g_nvapi_tried = false;
int g_driver_low_latency = -1, g_driver_vrr = -1, g_driver_vsync = -1;
int64_t g_driver_checked = 0;

std::string DriverText() {
  if (g_driver_low_latency < 0) return "not known";
  return Format("Reflex low latency mode %s, G-SYNC %s, V-Sync forced by NVIDIA's settings: %s",
                g_driver_low_latency ? "on" : "off", g_driver_vrr ? "active" : "not active",
                g_driver_vsync ? "yes" : "no");
}

void QueryDriver(device* dev, int64_t now) {
  if (now - g_driver_checked < g_qpf) return;
  g_driver_checked = now;
  if (!g_nvapi_tried) {
    g_nvapi_tried = true;
    const HMODULE nvapi = GetModuleHandleW(L"nvapi64.dll");  // loaded by the game's Streamline on NVIDIA GPUs
    const auto query =
        nvapi ? reinterpret_cast<NvQueryInterface>(GetProcAddress(nvapi, "nvapi_QueryInterface")) : nullptr;
    const auto initialize = query ? reinterpret_cast<NvInitialize>(query(0x0150E828)) : nullptr;
    if (initialize != nullptr && initialize() == 0) {
      g_get_sleep_status = reinterpret_cast<NvGetSleepStatus>(query(0xAEF96CA1));
      g_get_latency = reinterpret_cast<NvGetLatency>(query(0x1A587F9C));
    }
  }
  if (g_get_sleep_status == nullptr || dev->get_api() != device_api::d3d12) return;
  SleepStatus status{};
  status.version = sizeof(SleepStatus) | (1u << 16);
  if (g_get_sleep_status(reinterpret_cast<IUnknown*>(dev->get_native()), &status) != 0) return;
  const int low = status.low_latency_mode != 0, vrr = status.fullscreen_vrr != 0, vsync = status.panel_vsync_on != 0;
  if (low == g_driver_low_latency && vrr == g_driver_vrr && vsync == g_driver_vsync) return;
  g_driver_low_latency = low, g_driver_vrr = vrr, g_driver_vsync = vsync;
  g_part.Log(reshade::log::level::info, "NVIDIA driver: " + DriverText() + ".");
}

void SampleAdaptive(swapchain* chain) {
  device* dev = chain->get_device();
  const resource buffer = chain->get_current_back_buffer();
  if (!buffer.handle) return;
  const auto size = dev->get_resource_desc(buffer).texture;
  const double scale = std::clamp(double(size.width) * size.height / (3840. * 2160.), .25, 2.);
  double busy_ms = 0, ai_ms = 0;
  static uint64_t last_id = 0;
  if (g_get_latency && dev->get_api() == device_api::d3d12) {
    Latency report{};
    report.version = sizeof(report) | (1u << 16);
    if (g_get_latency(reinterpret_cast<IUnknown*>(dev->get_native()), &report) == 0) {
      int count = 0;
      for (int i = 63; i >= 56; --i) {
        const auto& frame = report.frames[i];
        if (frame.id <= last_id || !frame.busy_us) continue;
        ++count;
        busy_ms += frame.busy_us * .001;
        ai_ms += frame.ai_us * .001;
      }
      last_id = report.frames[63].id;
      busy_ms = count >= 3 ? busy_ms / count : 0;
      ai_ms = count >= 3 ? ai_ms / count : 0;
    }
  }
  g_adaptive.Sample(g_shown_fps, g_rendered_fps, busy_ms, scale, g_maximum, g_dynamic_status, g_weight, ai_ms);
  if (g_log_stats)
    g_part.Log(reshade::log::level::info,
               Format("Adaptive %dx observed %.1f/%.1f, GPU %.2f AI %.2f base %.2f ms, scale %.2f, vote %dx", g_applied,
                      g_rendered_fps, g_shown_fps, busy_ms, ai_ms, g_adaptive.base_ms, scale, g_adaptive.pending));
}

void SetReflex(bool on) {
  if (g_reflex_call == nullptr) return;
  g_reflex.Set(on);
  g_part.Log(reshade::log::level::info, on ? "NVIDIA Reflex kept on, also without frame generation."
                                           : "NVIDIA Reflex as the game has it: on only with frame generation.");
}

// Points the mode's call at the add-on's switch. At startup, before the game renders.
void InstallReflex(const uint8_t* handle_max_tick_rate) {
  if (!code::FindReflexModeCall(g_image, handle_max_tick_rate, &g_reflex_site)) {
    g_reflex_status = "the game's (its Reflex code was not found)";
    g_part.Log(reshade::log::level::warning,
               "NVIDIA Reflex: the mode's code in HandleMaxTickRate was not found; the game's.");
    return;
  }
  int32_t disp = 0;
  if (!code::MakeReflexSwitch(g_reflex_site.call, g_reflex_site.check, g_reflex_setting, &g_reflex) ||
      !code::Displacement(g_reflex_site.call, code::kCallSize, g_reflex.code, &disp)) {
    g_reflex_status = "the game's (no memory within reach of its code)";
    g_part.Log(reshade::log::level::warning, "NVIDIA Reflex: no memory within reach of its code; the game's.");
    return;
  }
  memcpy(&g_reflex_disp, g_reflex_site.call + 1, 4);
  if (!code::WriteDisplacement(g_reflex_site.call, code::kCallSize, disp)) {
    g_reflex_status = "the game's (its code could not be changed)";
    return;
  }
  g_reflex_call = g_reflex_site.call;
  g_part.Log(
      reshade::log::level::info,
      Format("NVIDIA Reflex's mode (call at rva 0x%X) goes through the add-on: %s.", g_image.Rva(g_reflex_call),
             g_reflex_setting ? "on, also without frame generation" : "the game's, on only with frame generation"));
}

void SetMode(Mode mode) {
  g_mode = mode;
  g_part.Log(reshade::log::level::info,
             mode == Mode::game ? "Limit off: the game's own frame-rate option."
                                : "Limit on: " + ShownLimitText(mode) + (mode == Mode::test ? " (TestLimit)." : "."));
}

// Every present, generated frames included (frame generation may present them from another thread).
void OnPresent(command_queue*, swapchain* swapchain, const rect*, const rect*, uint32_t, const rect*) {
  g_presents.fetch_add(1, std::memory_order_relaxed);
  if (!g_active && g_reflex_call == nullptr) return;
  std::unique_lock lock(g_mutex, std::try_to_lock);
  if (!lock.owns_lock()) return;
  if (KeyPressed(g_reflex_key, g_reflex_down)) SetReflex(!g_reflex.Get());
  const int64_t now = Qpc();
  QueryDriver(swapchain->get_device(), now);
  if (!g_active) return;
  UpdateRefreshRate(static_cast<HWND>(swapchain->get_hwnd()), now);
  if (KeyPressed(g_toggle_key, g_toggle_down)) {
    const Mode mode = g_mode.load();
    SetMode(mode == Mode::limit  ? (g_test_limit > 0 ? Mode::test : Mode::game)
            : mode == Mode::test ? Mode::game
                                 : Mode::limit);
  }
  if (now - g_window_start >= g_qpf / 4) Measure(now, swapchain);
  Apply();
  LogStats(now);
}

// ---------------------------------------------------------------------------------------------
// Overlay

void OnOverlay(effect_runtime*) {
  std::unique_lock lock(g_mutex);
  if (g_reflex_call != nullptr) {
    bool reflex = g_reflex.Get();
    if (ImGui::Checkbox("NVIDIA Reflex also without frame generation", &reflex)) SetReflex(reflex);
    ImGui::SetItemTooltip(
        "The game runs Reflex (Low Latency) only while DLSS frame generation is on.\n"
        "Switches for this session; Reflex in the ini sets it for the next start.");
  }
  ImGui::Text("NVIDIA Reflex: %s", ReflexNow().c_str());
  ImGui::TextWrapped("NVIDIA driver: %s", DriverText().c_str());
  ImGui::SetItemTooltip("What the driver reports for the game's device (NvAPI_D3D_GetSleepStatus), once a second.");
  if (g_reflex_key != 0) ImGui::Text("Reflex key: %s", ff7r::KeyName(g_reflex_key).c_str());
  ImGui::Spacing();
  if (!g_active) {
    ImGui::TextWrapped("Frame limit not working: %s", g_status.c_str());
    return;
  }
  const Mode mode = g_mode.load();
  bool on = mode != Mode::game;
  if (ImGui::Checkbox("Limit the frames the display shows", &on)) SetMode(on ? Mode::limit : Mode::game);
  ImGui::SetItemTooltip(
      "Off: the game's own frame-rate option, which limits rendered frames only.\n"
      "Switches for this session; Enabled in the ini sets it for the next start.");
  bool automatic = g_limit < 0;
  if (ImGui::Checkbox("A little below the display's refresh rate", &automatic)) {
    g_limit = automatic ? -1 : (g_refresh > 3 ? g_refresh - 3 : 120);
    g_part.WriteIniInt(L"Limit", g_limit);
  }
  ImGui::SetItemTooltip("3 below: %d at %d Hz. Keeps a G-SYNC or FreeSync display in its variable refresh range.",
                        g_refresh - 3, g_refresh);
  if (!automatic) {
    static int pending = -1;
    if (pending < 0 || !ImGui::IsAnyItemActive()) pending = g_limit;
    ImGui::SliderInt("Shown frames per second", &pending, 0, 480, pending == 0 ? "no limit" : "%d");
    if (ImGui::IsItemDeactivatedAfterEdit()) {
      g_limit = pending;
      g_part.WriteIniInt(L"Limit", g_limit);
      g_part.Log(reshade::log::level::info, "Limit set to " + ShownLimitText(Mode::limit) + ".");
    }
    ImGui::SetItemTooltip("Saved as Limit in the ini. 0 removes the fixed limit. Dynamic FG still leaves headroom.");
  }
  ImGui::Spacing();
  static const char* const modes[] = {"Game setting", "NVIDIA Dynamic", "Adaptive"};
  if (ImGui::Combo("DLSS Frame Generation", &g_dynamic, modes, 3)) {
    g_adaptive = {};
    g_part.WriteIniInt(L"DynamicFG", g_dynamic);
  }
  ImGui::SetItemTooltip(
      "Enable DLSS Frame Generation in the game. Both automatic modes need NPC Motion,\n"
      "Streamline 2.14+ and Dynamic FG support. NVIDIA Dynamic targets 100 FPS.\n"
      "Adaptive chooses the multiplier using your preference below. Both respect a lower frame limit.");
  if (g_dynamic == kAdaptive) {
    ImGui::TextUnformatted("Responsiveness  <->  Smoothness");
    ImGui::SliderInt("Generated frame value", &g_weight, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
    if (ImGui::IsItemDeactivatedAfterEdit()) g_part.WriteIniInt(L"GeneratedFrameWeight", g_weight);
    ImGui::SetItemTooltip(
        "At 25%%, four generated frames are worth one rendered frame. 0%% keeps 1x.\n"
        "Higher values favor smoother motion. Reflex leaves about 10%% below refresh. Brief bursts are possible.");
  }
  if (g_dynamic) {
    if (!on) ImGui::TextUnformatted("Enable the frame limit above to use automatic frame generation.");
    else if (!g_refresh) ImGui::TextUnformatted("Waiting for the display refresh rate.");
    else if (g_dynamic == kAdaptive && !g_frames.count)
      ImGui::TextUnformatted("Adaptive needs the game's render counter. Using regular frame generation.");
    else if (g_dynamic == kAdaptive ? !ff7r::links::AdaptiveFg().fn : !ff7r::links::DynamicFg().fn)
      ImGui::TextUnformatted("Automatic frame generation needs a matching NPC Motion add-on.");
    else if (g_dynamic_status < 0) {
      ImGui::TextWrapped("Automatic mode unavailable. %s Using regular frame generation.",
                         g_dynamic_status == ff7r::links::kFgWaiting    ? "Check Streamline 2.14+ and Reflex."
                         : g_dynamic_status == ff7r::links::kFgDeclined ? "The driver declined the request."
                                                                        : "Streamline did not report support.");
    } else if (!g_dynamic_status) ImGui::TextUnformatted("Waiting for DLSS Frame Generation in the game.");
    else {
      if (g_sync_supported && g_sync) {
        if (ImGui::Checkbox("Request VSync with automatic FG", &g_dynamic_sync))
          g_part.WriteIniInt(L"DynamicVSync", g_dynamic_sync ? 1 : 0);
        ImGui::SetItemTooltip(
            "VSync can override the generation target and increase latency. Driver settings take precedence.");
      } else ImGui::TextUnformatted("Game-controlled VSync unavailable with frame generation.");
      if (g_dynamic == kNvidia && (g_driver_vsync == 1 || ReadInt(g_sync) > 0))
        ImGui::TextWrapped("VSync can override the generation target and aim closer to refresh.");
    }
  }
  ImGui::Spacing();
  ImGui::Text("Now: %.1f frames shown and %.1f rendered per second", g_shown_fps, g_rendered_fps);
  ImGui::TextWrapped("Shown per rendered frame: %d (%s)", g_per_frame,
                     g_counted ? "counted" : "from the frame generation setting: no game frames counted");
  ImGui::SetItemTooltip("Rounded over recent frames. Dynamic FG can vary between 1x and 6x.");
  if (mode == Mode::game) ImGui::Text("Rendered frames: the game's limit (%.2f per second)", g_rendered_limit);
  else if (g_dynamic_status > 0 && g_applied)
    ImGui::Text("Adaptive: %dx of up to %dx   Reflex limit: %d FPS on %d Hz", g_applied, g_maximum, g_dynamic_status,
                g_refresh);
  else if (g_dynamic_status > 0)
    ImGui::Text("Generation target: %d FPS   Reflex limit: %d FPS on %d Hz",
                ff7r::links::GenerationTarget(g_dynamic_status), g_dynamic_status, g_refresh);
  else if (g_rendered_limit > 0.0f)
    ImGui::Text("Limit: %s, so %.2f rendered", ShownLimitText(mode).c_str(), g_rendered_limit);
  else ImGui::Text("Limit: none");
  const int option = static_cast<int>(std::lround(g_game_value / 0.999f));
  ImGui::Text("The game's frame-rate option: %s%s", option > 0 ? (std::to_string(option) + " fps").c_str() : "no limit",
              mode == Mode::game ? "" : " (replaced)");
  ImGui::SetItemTooltip("t.MaxFPS = %.2f. The game's options menu still sets and saves it.", g_game_value);
  if (g_sync != nullptr) {
    if (g_game_sync > 1) ImGui::Text("VSync interval: 1 (the game's %d lowered while the limit is on)", g_game_sync);
    else ImGui::Text("VSync interval: %d%s", ReadInt(g_sync), ReadInt(g_sync) == 0 ? " (the game's VSync is off)" : "");
  }
  if (g_toggle_key != 0)
    ImGui::TextWrapped("Toggle key: %s (%s)", ff7r::KeyName(g_toggle_key).c_str(),
                       g_test_limit > 0 ? "Limit, TestLimit, the game's" : "this limit or the game's");
  if (mode == Mode::test) ImGui::Text("TestLimit in use: %d shown frames per second", g_test_limit);
}

// ---------------------------------------------------------------------------------------------
// Startup and unload

void Initialize() {
  g_limit = g_part.ReadIniInt(L"Limit", -1);
  g_dynamic = std::clamp(g_part.ReadIniInt(L"DynamicFG", 0), 0, 2);
  g_weight = std::clamp(g_part.ReadIniInt(L"GeneratedFrameWeight", 25), 0, 100);
  g_dynamic_sync = g_part.ReadIniInt(L"DynamicVSync", 0) != 0;
  g_test_limit = std::max(0, g_part.ReadIniInt(L"TestLimit", 0));
  g_toggle_key = g_part.ReadIniInt(L"ToggleKey", 0);
  g_log_stats = g_part.ReadIniInt(L"LogStats", 0) != 0;
  g_mode = g_part.ReadIniInt(L"Enabled", 1) != 0 ? Mode::limit : Mode::game;
  g_reflex_setting = g_part.ReadIniInt(L"Reflex", 1) != 0;
  g_reflex_key = g_part.ReadIniInt(L"ReflexKey", 0);
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_qpf = f.QuadPart;

  const int64_t start = Qpc();
  g_image = code::Sections(GetModuleHandleW(nullptr));

  // The Streamline tick-rate handler: its HandleMaxTickRate counts game frames and holds Reflex's mode.
  std::string frames;
  void** const vtable = code::FindVtable(g_image, kHandlerClass);
  void* const function = vtable != nullptr ? vtable[code::kHandleMaxTickRateSlot] : nullptr;
  if (function != nullptr && g_image.text.Contains(function)) InstallReflex(static_cast<const uint8_t*>(function));
  if (function != nullptr && g_image.text.Contains(function) && code::MakeCallCounter(function, &g_frames) &&
      g_frames.Publish(&vtable[code::kHandleMaxTickRateSlot], function)) {
    g_handler_slot = &vtable[code::kHandleMaxTickRateSlot];
    g_handler_function = function;
    frames = Format("game frames counted at the Streamline tick-rate handler (vtable rva 0x%X)", g_image.Rva(vtable));
  } else {
    g_frames = {};
    frames =
        "the Streamline tick-rate handler was not found, so shown frames per rendered frame follow the frame "
        "generation setting (2 when it is on)";
    if (vtable == nullptr) g_reflex_status = "the game's (the Streamline tick-rate handler was not found)";
  }

  const wchar_t* const names[3] = {L"t.MaxFPS", L"r.FrameGeneration.Method", L"rhi.SyncInterval"};
  uint8_t* objects[3];
  code::FindAutoVariables(g_image, names, 3, objects);
  if (objects[0] == nullptr) {
    g_status = "t.MaxFPS was not found in the game's executable (another game version?); the game keeps its own limit.";
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  g_max_fps = reinterpret_cast<float* const*>(objects[0] + code::kAutoVariableData);
  if (objects[1] != nullptr) g_frame_gen = reinterpret_cast<int32_t* const*>(objects[1] + code::kAutoVariableData);
  if (objects[2] != nullptr) g_sync = reinterpret_cast<int32_t* const*>(objects[2] + code::kAutoVariableData);
  if (*g_max_fps == nullptr) {
    g_status = "t.MaxFPS has no values yet; the game keeps its own limit.";
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  const std::vector<uint8_t*> loads = code::FindLoads(g_image, g_max_fps);
  uint8_t* const site = code::FindLimiterLoad(g_image, loads);
  if (site == nullptr) {
    g_status = Format(
        "the engine's frame-rate limiter was not found (%zu reads of t.MaxFPS; another game version?); "
        "the game keeps its own limit.",
        loads.size());
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  int32_t disp = 0;
  if (!code::MakeLimitValue(site, GameValue(), &g_value) ||
      !code::Displacement(site, code::kLimiterLoadSize, g_value.pointer, &disp)) {
    g_status = "no memory within reach of the engine's frame-rate limiter; the game keeps its own limit.";
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  memcpy(&g_limiter_disp, site + code::kLimiterLoadSize - 4, 4);
  if (!code::WriteDisplacement(site, code::kLimiterLoadSize, disp)) {
    g_status = "the engine's frame-rate limiter could not be changed; the game keeps its own limit.";
    g_part.Log(reshade::log::level::warning, g_status);
    return;
  }
  g_limiter_load = site;
  g_active = true;

  const double ms = 1000.0 * static_cast<double>(Qpc() - start) / static_cast<double>(g_qpf);
  g_status = "working";
  g_part.Log(
      reshade::log::level::info,
      Format("The engine's frame-rate limiter (rva 0x%X) reads the add-on's limit; %s; r.FrameGeneration.Method %s, "
             "rhi.SyncInterval %s. Limit: %s%s. Found in %.0f ms.",
             g_image.Rva(site), frames.c_str(), g_frame_gen != nullptr ? "found" : "not found",
             g_sync != nullptr ? "found" : "not found", LimitSetting().c_str(),
             g_mode.load() == Mode::game ? " (off: Enabled=0, the game's own limit applies)" : "", ms));
}

// Puts back what was changed in the game's code and values. The routine and the value page stay: a thread may still be
// in them.
void Restore() {
  if (g_reflex_call != nullptr) code::WriteDisplacement(g_reflex_call, code::kCallSize, g_reflex_disp);
  g_reflex_call = nullptr;
  if (g_handler_slot != nullptr) code::ReplacePointer(g_handler_slot, g_frames.code, g_handler_function);
  g_handler_slot = nullptr;
  if (g_limiter_load != nullptr) code::WriteDisplacement(g_limiter_load, code::kLimiterLoadSize, g_limiter_disp);
  g_limiter_load = nullptr;
  if (g_game_sync >= 0 && ReadInt(g_sync) == 1) WriteInt(g_sync, g_game_sync);
  g_game_sync = -1;
  g_active = false;
}

void Load(HMODULE) {
  Initialize();
  reshade::register_event<reshade::addon_event::present>(OnPresent);
}

void Unload() {
  reshade::unregister_event<reshade::addon_event::present>(OnPresent);
}

// Puts the game's code back, so that a later load finds it as the game has it (PartsMain).
void Unloaded(bool process_ending) {
  if (process_ending) return;
  std::lock_guard lock(g_mutex);
  Restore();
}

}  // namespace

constinit const ff7r::PartEntry ff7r::parts::kFrameLimit{.part = &g_part,
                                                         .title = "Frame Limit",
                                                         .load = Load,
                                                         .unload = Unload,
                                                         .unloaded = Unloaded,
                                                         .overlay = OnOverlay};
