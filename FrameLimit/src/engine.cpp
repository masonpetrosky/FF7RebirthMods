// Owns engine discovery, redirections and restoration for FrameLimit.
// SPDX-License-Identifier: MIT
#include "engine.hpp"

#include <windows.h>
#include <unknwn.h>
#define ImTextureID ImU64
#include <imgui.h>

#include <reshade.hpp>

#include "common/part.hpp"
#include "frame_util.hpp"
#include "game_code.hpp"

namespace framelimit::engine {
namespace code = framelimit::game_code;

namespace {
constexpr const char kHandlerClass[] = ".?AVFStreamlineMaxTickRateHandler@@";

// What was found in the game's executable.
code::Image g_image;
float* const* g_max_fps = nullptr;      // t.MaxFPS: the pointer to its values (game thread, render thread)
int32_t* const* g_frame_gen = nullptr;  // r.FrameGeneration.Method: 0 = off
int32_t* const* g_sync = nullptr;       // rhi.SyncInterval
code::Redirect<code::kLimiterLoadSize> g_limiter_load;
code::LimitValue g_value;            // what the engine waits for
void** g_handler_slot = nullptr;     // FStreamlineMaxTickRateHandler::HandleMaxTickRate, counted by g_frames
void* g_handler_function = nullptr;  // the game's function in that slot
code::CallCounter g_frames;
code::ReflexSite g_reflex_site;  // Reflex's mode: the call in HandleMaxTickRate and the game's check
code::ReflexSwitch g_reflex;     // where that call goes instead
code::Redirect<code::kCallSize> g_reflex_call;
std::string g_reflex_status = "not set up";
bool g_active = false;  // the engine's limiter reads g_value
std::string g_status;   // what happened at startup, for the overlay

int32_t g_game_sync = -1;  // rhi.SyncInterval the game had set before the add-on lowered it to 1; -1 = not lowered

}  // namespace

bool Active() {
  return g_active;
}
const std::string& Status() {
  return g_status;
}
bool HasCounter() {
  return g_frames.count != nullptr;
}
uint64_t Frames() {
  return HasCounter() ? g_frames.Count() : 0;
}
bool HasSync() {
  return g_sync != nullptr;
}
int32_t OriginalSync() {
  return g_game_sync;
}
bool HasReflex() {
  return g_reflex_call.site != nullptr;
}
bool ReflexEnabled() {
  return g_reflex.Get();
}
void SetLimit(float rendered) {
  if (rendered != g_value.Get()) g_value.Set(rendered);
}

static int32_t ReadInt(int32_t* const* variable) {
  if (variable == nullptr || *variable == nullptr) return -1;
  return std::atomic_ref<int32_t>((*variable)[0]).load(std::memory_order_relaxed);
}

float GameValue() {
  if (*g_max_fps == nullptr) return 0.0f;
  return std::atomic_ref<float>((*g_max_fps)[0]).load(std::memory_order_relaxed);
}

static void WriteInt(int32_t* const* variable, int32_t value) {
  std::atomic_ref<int32_t>((*variable)[0]).store(value, std::memory_order_relaxed);
  std::atomic_ref<int32_t>((*variable)[1]).store(value, std::memory_order_relaxed);
}

// While the add-on's limit is on, a VSync interval of more than one refresh (the game's own limit with VSync)
// becomes 1.
void ApplySyncInterval(ff7r::Part& part, bool ours, bool dynamic_sync) {
  if (g_sync == nullptr || *g_sync == nullptr) return;
  const int32_t now = ReadInt(g_sync);
  if (dynamic_sync && now == 0) {
    g_game_sync = now;
    WriteInt(g_sync, 1);
    part.Log(reshade::log::level::info, "Dynamic FG requested VSync.");
  } else if (ours && now > 1) {
    part.Log(reshade::log::level::info,
             Format("rhi.SyncInterval: the game's %d (VSync every %d refreshes) lowered to 1 while "
                    "the limit is on.",
                    now, now));
    g_game_sync = now;
    WriteInt(g_sync, 1);
  } else if ((!ours && g_game_sync > 1) || (!dynamic_sync && g_game_sync == 0)) {
    if (now == 1) {
      WriteInt(g_sync, g_game_sync);
      part.Log(reshade::log::level::info, Format("rhi.SyncInterval: back to the game's %d.", g_game_sync));
    }
    g_game_sync = -1;
  }
}

int32_t SyncInterval() {
  return ReadInt(g_sync);
}
int32_t FrameGeneration() {
  return ReadInt(g_frame_gen);
}

// NVIDIA Reflex

static bool Flag(const uint8_t* flag) {
  return flag != nullptr && std::atomic_ref<uint8_t>(*const_cast<uint8_t*>(flag)).load() != 0;
}

// What Reflex runs as now: the game gives it Low Latency only while DLSS frame generation is available and on.
std::string ReflexNow() {
  if (g_reflex_call.site == nullptr) return g_reflex_status;
  if (!Flag(g_reflex_site.available)) return "not available (needs an NVIDIA GPU and driver with Reflex)";
  if (g_reflex.Get()) return "on (kept on by the add-on)";
  return Flag(g_reflex_site.enabled) ? "on (frame generation is on)"
                                     : "off (the game's: on only with frame generation)";
}

void SetReflex(ff7r::Part& part, bool on) {
  if (g_reflex_call.site == nullptr) return;
  g_reflex.Set(on);
  part.Log(reshade::log::level::info, on ? "NVIDIA Reflex kept on, also without frame generation."
                                         : "NVIDIA Reflex as the game has it: on only with frame generation.");
}

// Points the mode's call at the add-on's switch. At startup, before the game renders.
static void InstallReflex(ff7r::Part& part, bool reflex, const uint8_t* handle_max_tick_rate) {
  if (!code::FindReflexModeCall(g_image, handle_max_tick_rate, &g_reflex_site)) {
    g_reflex_status = "the game's (its Reflex code was not found)";
    part.Log(reshade::log::level::warning,
             "NVIDIA Reflex: the mode's code in HandleMaxTickRate was not found; the game's.");
    return;
  }
  int32_t disp = 0;
  if (!code::MakeReflexSwitch(g_reflex_site.call, g_reflex_site.check, reflex, &g_reflex) ||
      !code::Displacement(g_reflex_site.call, code::kCallSize, g_reflex.code, &disp)) {
    g_reflex_status = "the game's (no memory within reach of its code)";
    part.Log(reshade::log::level::warning, "NVIDIA Reflex: no memory within reach of its code; the game's.");
    return;
  }
  if (!g_reflex_call.Install(g_reflex_site.call, disp)) {
    g_reflex_status = "the game's (its code could not be changed)";
    return;
  }
  part.Log(
      reshade::log::level::info,
      Format("NVIDIA Reflex's mode (call at rva 0x%X) goes through the add-on: %s.", g_image.Rva(g_reflex_call.site),
             reflex ? "on, also without frame generation" : "the game's, on only with frame generation"));
}

void Install(ff7r::Part& part, bool reflex, int64_t frequency, const std::string& limit, bool disabled) {
  const int64_t start = Qpc();
  g_image = code::Sections(GetModuleHandleW(nullptr));

  // The Streamline tick-rate handler: its HandleMaxTickRate counts game frames and holds Reflex's mode.
  std::string frames;
  void** const vtable = code::FindVtable(g_image, kHandlerClass);
  void* const function = vtable != nullptr ? vtable[code::kHandleMaxTickRateSlot] : nullptr;
  if (function != nullptr && g_image.text.Contains(function))
    InstallReflex(part, reflex, static_cast<const uint8_t*>(function));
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
    part.Log(reshade::log::level::warning, g_status);
    return;
  }
  g_max_fps = reinterpret_cast<float* const*>(objects[0] + code::kAutoVariableData);
  if (objects[1] != nullptr) g_frame_gen = reinterpret_cast<int32_t* const*>(objects[1] + code::kAutoVariableData);
  if (objects[2] != nullptr) g_sync = reinterpret_cast<int32_t* const*>(objects[2] + code::kAutoVariableData);
  if (*g_max_fps == nullptr) {
    g_status = "t.MaxFPS has no values yet; the game keeps its own limit.";
    part.Log(reshade::log::level::warning, g_status);
    return;
  }
  const std::vector<uint8_t*> loads = code::FindLoads(g_image, g_max_fps);
  uint8_t* const site = code::FindLimiterLoad(g_image, loads);
  if (site == nullptr) {
    g_status = Format(
        "the engine's frame-rate limiter was not found (%zu reads of t.MaxFPS; another game version?); "
        "the game keeps its own limit.",
        loads.size());
    part.Log(reshade::log::level::warning, g_status);
    return;
  }
  int32_t disp = 0;
  if (!code::MakeLimitValue(site, GameValue(), &g_value) ||
      !code::Displacement(site, code::kLimiterLoadSize, g_value.pointer, &disp)) {
    g_status = "no memory within reach of the engine's frame-rate limiter; the game keeps its own limit.";
    part.Log(reshade::log::level::warning, g_status);
    return;
  }
  if (!g_limiter_load.Install(site, disp)) {
    g_status = "the engine's frame-rate limiter could not be changed; the game keeps its own limit.";
    part.Log(reshade::log::level::warning, g_status);
    return;
  }
  g_active = true;

  const double ms = 1000.0 * static_cast<double>(Qpc() - start) / static_cast<double>(frequency);
  g_status = "working";
  part.Log(
      reshade::log::level::info,
      Format("The engine's frame-rate limiter (rva 0x%X) reads the add-on's limit; %s; r.FrameGeneration.Method %s, "
             "rhi.SyncInterval %s. Limit: %s%s. Found in %.0f ms.",
             g_image.Rva(site), frames.c_str(), g_frame_gen != nullptr ? "found" : "not found",
             g_sync != nullptr ? "found" : "not found", limit.c_str(),
             disabled ? " (off: Enabled=0, the game's own limit applies)" : "", ms));
}

// Puts back what was changed in the game's code and values. The routine and the value page stay: a thread may still be
// in them.
void Restore() {
  if (!g_reflex_call.Restore()) OutputDebugStringA("FrameLimit: Reflex call changed or unwritable during unload.\n");
  if (g_handler_slot != nullptr) code::ReplacePointer(g_handler_slot, g_frames.code, g_handler_function);
  g_handler_slot = nullptr;
  if (!g_limiter_load.Restore()) OutputDebugStringA("FrameLimit: limiter load changed or unwritable during unload.\n");
  if (g_game_sync >= 0 && ReadInt(g_sync) == 1) WriteInt(g_sync, g_game_sync);
  g_game_sync = -1;
  g_active = false;
}

}  // namespace framelimit::engine
