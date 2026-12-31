// What every one of our add-ons does the same way, part by part (docs/one-addon.md, steps 3b and 4): each part's log
// lines, settings and keys (common/part.hpp), and the DllMain that registers the add-on with ReShade and loads and
// unloads its parts: PartsMain for a standalone add-on, one part; CombinedMain for the combined add-on, all of them
// (FF7RebirthMods.addon64, Combined/).
// The add-on includes <reshade.hpp> before this header, and <imgui.h> before that, with ImTextureID defined: ReShade
// sets up its overlay functions only when it sees ImGui.
// SPDX-License-Identifier: MIT
#pragma once

#ifndef RESHADE_API_VERSION
#error "include <reshade.hpp> (after <imgui.h>) before common/addon.hpp"
#endif
#ifndef IMGUI_VERSION_NUM
#error "include <imgui.h> (with ImTextureID defined) before <reshade.hpp> and common/addon.hpp"
#endif

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include "common/closing_fault.hpp"
#include "common/part.hpp"
#include "common/runtime_watch.hpp"

namespace ff7r {

// The add-on's background thread (common/background.hpp: its parts' log lines) runs while a device lives. At the
// process's end Windows has ended it before the add-on is told.
namespace background {
inline void OnInitDevice(reshade::api::device*) {
  Background().Start();
}
inline void OnDestroyDevice(reshade::api::device*) {
  if (const auto lost = Background().dropped())
    Part("Common").Log(reshade::log::level::warning, "Background jobs dropped since load: " + std::to_string(lost));
  Background().Stop();
}
// After ReShade's register_addon, before any part loads: the thread starts before a part's init_device runs.
inline void Register() {
  reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
  reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
}
}  // namespace background

// Ends a game that crashed while it closed. It closes its window and its swap chains, then destroys its objects, and
// 3 s later it is gone. Now and then it crashes there in its own code (its characters' rigs, closed in a scene that
// streams), and the crash handler, which runs the program's exit once more, crashes too and waits for itself: no
// window, all its memory kept, and Steam shows the game as running until someone ends it by hand
// (docs/one-addon.md, "The game that does not close"). So the crash itself ends the game (common/closing_fault.hpp),
// and where that did not see it, no swap chain and no window for this long is an end.
namespace stuck_exit {
inline constexpr std::chrono::seconds kWait{45};
inline RuntimeWatch g_watch;
// Keep alarm scheduling in runtime order even if two swap chains change concurrently.
inline std::mutex g_runtime_events;
inline const Part* g_speaker = nullptr;  // whose log line says so

inline bool HasWindow() {
  bool found = false;
  EnumWindows(
      [](HWND window, LPARAM out) -> BOOL {
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (process != GetCurrentProcessId() || !IsWindowVisible(window)) return TRUE;
        *reinterpret_cast<bool*>(out) = true;
        return FALSE;
      },
      reinterpret_cast<LPARAM>(&found));
  return found;
}
inline bool Closed() {
  return g_watch.Armed() && !HasWindow();
}
inline void SayFault(uint32_t at) {
  char line[96];
  std::snprintf(line, sizeof(line), "The game crashed while closing, at exe+0x%x. Ending it.", at);
  g_speaker->Log(reshade::log::level::warning, line);
}
inline void OnInitRuntime(reshade::api::effect_runtime*) {
  std::lock_guard lock(g_runtime_events);
  g_watch.Attach();
  Background().CancelAlarm();
}
inline void OnDestroyRuntime(reshade::api::effect_runtime*) {
  std::lock_guard lock(g_runtime_events);
  const auto ticket = g_watch.Detach();
  if (!ticket) return;
  Background().SetAlarm(kWait, [ticket] {
    if (!g_watch.Current(ticket) || HasWindow()) return;
    g_speaker->Log(reshade::log::level::warning,
                   "The game crashed while closing and left its process behind. Ending it.");
    // The log job can stall. Check the window and the same runtime lifetime again after it.
    Background().Save(L"closing-followup", [ticket] {
      g_watch.Finish(ticket, HasWindow, [] { TerminateProcess(GetCurrentProcess(), 0); });
    });
  });
}
inline void Register(const Part& speaker) {
  g_speaker = &speaker;
  closing_fault::Register({Closed, SayFault});
  reshade::register_event<reshade::addon_event::init_effect_runtime>(OnInitRuntime);
  reshade::register_event<reshade::addon_event::destroy_effect_runtime>(OnDestroyRuntime);
}
}  // namespace stuck_exit

// What the add-on does for one of its parts as it loads and unloads.
struct PartEntry {
  Part* part;                    // pointed at the add-on file before `load`
  const char* title;             // its name for the player (the combined add-on's overlay and log lines)
  void (*load)(HMODULE module);  // after ReShade's register_addon: reads its settings, registers its events
  void (*unload)() = nullptr;    // before ReShade's unregister_addon
  void (*unloaded)(bool process_ending) = nullptr;  // after it: puts back what the part changed in the game's memory
  void (*overlay)(reshade::api::effect_runtime* runtime) = nullptr;  // its settings in ReShade's Add-ons tab
  void (*link)() = nullptr;  // in the combined add-on, before any part loads: points the links it gives
                             // (common/links.hpp) at its own functions
};

// Our parts, in the order ReShade loads them as separate add-ons (by file name). Each is defined at the end of its
// part's addon.cpp.
namespace parts {
extern const PartEntry kAnisotropic;
extern const PartEntry kFrameLimit;
extern const PartEntry kNpcMotion;
extern const PartEntry kRayTracing;
extern const PartEntry kStreamingFix;
extern const PartEntry kVegetationAndHairFix;
}  // namespace parts

// A standalone add-on's DllMain: registers it with ReShade and loads its parts in the order given, each with its
// overlay; at unload, unloads them in the reverse order, unregisters the add-on (which also drops every event it
// registered) and tells each part it has gone. ReShade unloads its add-ons with the device while the game keeps
// running (the game creates a device at startup only to destroy it again), so a part puts the game's memory back then
// for a later load to find it as the game has it; when the process ends (`process_ending`) that is not needed.
inline BOOL PartsMain(HMODULE module, DWORD reason, LPVOID reserved, std::initializer_list<const PartEntry*> parts) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      background::Register();
      if (parts.size() != 0) stuck_exit::Register(*(*parts.begin())->part);
      for (const PartEntry* entry : parts) {
        entry->part->Locate(module);
        entry->load(module);
        if (entry->overlay != nullptr) reshade::register_overlay(nullptr, entry->overlay);
      }
      break;
    case DLL_PROCESS_DETACH:
      closing_fault::Remove();
      if (reserved != nullptr) Background().Abandon();
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry) {
        if ((*entry)->overlay != nullptr) reshade::unregister_overlay(nullptr, (*entry)->overlay);
        if ((*entry)->unload != nullptr) (*entry)->unload();
      }
      reshade::unregister_addon(module);
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry)
        if ((*entry)->unloaded != nullptr) (*entry)->unloaded(reserved != nullptr);
      break;
  }
  return TRUE;
}

namespace combined {

// One part of the combined add-on, and why it was left out (empty when it loaded).
struct Slot {
  const PartEntry* entry;
  std::string left_out;
};

inline std::vector<Slot>& Slots() {
  static std::vector<Slot> slots;
  return slots;
}

// The combined add-on's settings in ReShade's Add-ons tab: each part's under a header of its title, and a line for each
// part left out.
inline void DrawOverlay(reshade::api::effect_runtime* runtime) {
  for (const Slot& slot : Slots()) {
    ImGui::PushID(slot.entry);
    if (!slot.left_out.empty()) ImGui::TextDisabled("%s: %s", slot.entry->title, slot.left_out.c_str());
    else if (slot.entry->overlay == nullptr) ImGui::Text("%s: on", slot.entry->title);
    else if (ImGui::CollapsingHeader(slot.entry->title)) slot.entry->overlay(runtime);
    ImGui::PopID();
  }
}

// Missing standalone files are normal. A failed read or write must leave the
// completion key unset so that the next load can retry the import.
constexpr int kImportFailed = -2;
inline int TakeOver(const Part& own, const Part& part, const std::filesystem::path& old) {
  std::error_code ec;
  if (!std::filesystem::exists(old, ec)) return ec ? kImportFailed : -1;
  if (!std::filesystem::is_regular_file(old, ec)) return kImportFailed;
  std::wstring names(32767, L'\0');
  SetLastError(ERROR_SUCCESS);
  const DWORD length = GetPrivateProfileStringW(part.section.c_str(), nullptr, L"", names.data(),
                                                static_cast<DWORD>(names.size()), old.c_str());
  if (length >= names.size() - 2 || (!length && GetLastError() != ERROR_SUCCESS)) return kImportFailed;
  names.resize(length);
  // Journal the original destination before each write. On retry leave earlier keys
  // alone, including edits made after a partial import or failed completion marker.
  const auto progress = L"Importing_" + part.section;
  const auto resume = own.ReadIniString(progress.c_str(), L"");
  bool seeking = !resume.empty();
  int count = 0;
  for (size_t at = 0; at < names.size();) {
    size_t end = names.find(L'\0', at);
    if (end == std::wstring::npos) end = names.size();
    const std::wstring name = names.substr(at, end - at);
    at = end + 1;
    if (name.empty()) continue;
    const auto prefix = name + L"=";
    if (seeking && !resume.starts_with(prefix)) continue;
    const auto original = prefix + part.ReadIniString(name.c_str(), L"");
    if (original.size() >= 2047) return kImportFailed;
    if (seeking) {
      seeking = false;
      if (resume != original) continue;
    }
    std::wstring value(2048, L'\0');
    SetLastError(ERROR_SUCCESS);
    const DWORD size = GetPrivateProfileStringW(part.section.c_str(), name.c_str(), L"", value.data(),
                                                static_cast<DWORD>(value.size()), old.c_str());
    if (size >= value.size() - 1 || (!size && GetLastError() != ERROR_SUCCESS)) return kImportFailed;
    if (!own.WriteMigrationKey(progress.c_str(), original.c_str())) return kImportFailed;
    if (!part.WriteMigrationKey(name.c_str(), value.c_str())) return kImportFailed;
    ++count;
  }
  return seeking ? kImportFailed : count;
}

}  // namespace combined

// The combined add-on's DllMain: all parts in one file, with one settings file (`own.file`, each part in its section),
// one overlay and the links between the parts as calls. At the first start (no ImportedOldInis in the add-on's own
// section) each part's settings are taken over from its old ini next to the add-on. A part is left out when its
// section says Load=0 or when its standalone add-on is next to this one (that one keeps it: two would change the game
// twice). Otherwise loads and unloads as PartsMain.
inline BOOL CombinedMain(HMODULE module, DWORD reason, LPVOID reserved, Part& own,
                         std::initializer_list<const PartEntry*> parts) {
  std::vector<combined::Slot>& slots = combined::Slots();
  switch (reason) {
    case DLL_PROCESS_ATTACH: {
      if (!reshade::register_addon(module)) return FALSE;
      background::Register();
      stuck_exit::Register(own);
      own.Locate(module);
      const bool take_over = own.ReadIniString(L"ImportedOldInis", L"").empty();
      int taken = 0;
      bool import_failed = false;
      slots.clear();
      for (const PartEntry* entry : parts) {
        Part& part = *entry->part;
        const std::filesystem::path old_ini = part.file;  // FF7Rebirth<Name>.ini, its standalone add-on's
        const std::wstring standalone = std::filesystem::path(old_ini).replace_extension(L".addon64").wstring();
        part.file = own.file;
        part.Locate(module);
        if (take_over) {
          const auto marker = L"Imported_" + part.section;
          const bool done = own.ReadIniInt(marker.c_str(), 0) == 1;
          int keys = done ? -1 : combined::TakeOver(own, part, part.folder / old_ini);
          if (!done && keys != combined::kImportFailed && !own.WriteMigrationKey(marker.c_str(), L"1"))
            keys = combined::kImportFailed;
          if (keys == combined::kImportFailed) {
            import_failed = true;
            own.Log(reshade::log::level::warning, "Could not fully import " + old_ini.string());
          } else if (keys >= 0) {
            own.Log(reshade::log::level::info, std::string(entry->title) + ": " + std::to_string(keys) +
                                                   (keys == 1 ? " setting" : " settings") + " taken over from " +
                                                   old_ini.string() + ".");
            ++taken;
          }
        }
        combined::Slot slot{entry, {}};
        std::error_code ec;
        if (std::filesystem::exists(part.folder / standalone, ec)) {
          slot.left_out = "left to " + std::filesystem::path(standalone).string() + ", next to this add-on";
          own.Log(reshade::log::level::warning,
                  std::string(entry->title) + " is left to " + std::filesystem::path(standalone).string() +
                      ", which is next to this add-on (two would change the game twice); delete that file to use "
                      "this add-on's.");
        } else if (part.ReadIniInt(L"Load", 1) == 0) {
          slot.left_out = "off (Load=0)";
          own.Log(reshade::log::level::info, std::string(entry->title) + " is off (Load=0 in its section).");
        }
        slots.push_back(slot);
      }
      if (take_over) {
        if (import_failed || !own.WriteMigrationKey(L"ImportedOldInis", L"1")) {
          own.Log(reshade::log::level::warning, "Settings migration incomplete. Will retry on next load.");
        } else if (taken == 0) own.Log(reshade::log::level::info, "No settings of the separate add-ons to take over.");
      }
      for (const combined::Slot& slot : slots)
        if (slot.left_out.empty() && slot.entry->link != nullptr) slot.entry->link();
      for (const combined::Slot& slot : slots)
        if (slot.left_out.empty()) slot.entry->load(module);
      reshade::register_overlay(nullptr, combined::DrawOverlay);
      break;
    }
    case DLL_PROCESS_DETACH:
      closing_fault::Remove();
      if (reserved != nullptr) Background().Abandon();
      reshade::unregister_overlay(nullptr, combined::DrawOverlay);
      for (auto slot = slots.rbegin(); slot != slots.rend(); ++slot)
        if (slot->left_out.empty() && slot->entry->unload != nullptr) slot->entry->unload();
      reshade::unregister_addon(module);
      for (auto slot = slots.rbegin(); slot != slots.rend(); ++slot)
        if (slot->left_out.empty() && slot->entry->unloaded != nullptr) slot->entry->unloaded(reserved != nullptr);
      slots.clear();
      break;
  }
  return TRUE;
}

}  // namespace ff7r
