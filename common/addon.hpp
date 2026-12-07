// What every one of our add-ons does the same way, part by part (docs/one-addon.md, step 3b): each part's log lines,
// settings and keys, and the DllMain that registers the add-on with ReShade and loads and unloads its parts. A part's
// log lines are tagged [<Name>]; its settings are FF7Rebirth<Name>.ini next to the add-on, section [<Name>]. Today each
// add-on is one part; the combined add-on (step 4) will be all of them in one file.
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

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <initializer_list>
#include <iterator>
#include <string>

namespace ff7r {

// One part's log lines and settings. Each part keeps one for its code (`g_part` in its addon.cpp); PartsMain points it
// at the add-on file as the add-on loads.
struct Part {
  explicit Part(const char* name) : tag(std::string("[") + name + "] "), section(name, name + strlen(name)) {}

  std::string tag;               // the log lines' prefix: "[<Name>] "
  std::wstring section;          // the settings' section: <Name>
  std::filesystem::path folder;  // the add-on file's folder
  std::filesystem::path ini;     // its settings: FF7Rebirth<Name>.ini in that folder

  // The part is in the add-on file `module`.
  void Locate(HMODULE module) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(module, path, MAX_PATH);
    folder = std::filesystem::path(path).parent_path();
    ini = folder / (L"FF7Rebirth" + section + L".ini");
  }

  void Log(reshade::log::level level, const std::string& message) const {
    reshade::log::message(level, (tag + message).c_str());
  }

  int ReadIniInt(const wchar_t* key, int fallback) const {
    return static_cast<int>(GetPrivateProfileIntW(section.c_str(), key, fallback, ini.c_str()));
  }

  void WriteIniInt(const wchar_t* key, int value) const {
    WritePrivateProfileStringW(section.c_str(), key, std::to_wstring(value).c_str(), ini.c_str());
  }

  // `fallback` when the key is missing (at most 63 characters read).
  std::wstring ReadIniString(const wchar_t* key, const wchar_t* fallback) const {
    wchar_t text[64] = {};
    GetPrivateProfileStringW(section.c_str(), key, fallback, text, 64, ini.c_str());
    return text;
  }

  // `fallback` when the key is missing or not a finite number.
  float ReadIniFloat(const wchar_t* key, float fallback) const {
    wchar_t text[32] = {};
    GetPrivateProfileStringW(section.c_str(), key, L"", text, 32, ini.c_str());
    wchar_t* end = nullptr;
    const float value = wcstof(text, &end);
    return end != text && std::isfinite(value) ? value : fallback;
  }

  // With two decimals.
  void WriteIniFloat(const wchar_t* key, float value) const {
    wchar_t text[32];
    swprintf(text, 32, L"%.2f", value);
    WritePrivateProfileStringW(section.c_str(), key, text, ini.c_str());
  }
};

// What the add-on does for one of its parts as it loads and unloads (PartsMain).
struct PartEntry {
  Part* part;                             // pointed at the add-on file before `load`; null for a part with log and
                                          // settings of its own (Ray Tracing, until docs/one-addon.md step 3c)
  void (*load)(HMODULE module);           // after ReShade's register_addon: reads its settings, registers its events
                                          // and overlay
  void (*unload)();                       // before ReShade's unregister_addon, or null
  void (*unloaded)(bool process_ending);  // after it, or null: puts back what the part changed in the game's memory
};

// Our parts, in the order ReShade loads them as separate add-ons (by file name). Each is defined at the end of its
// part's addon.cpp.
namespace parts {
extern const PartEntry kAnisotropic;
extern const PartEntry kFrameLimit;
extern const PartEntry kNpcMotion;
extern const PartEntry kRayTracing;
extern const PartEntry kVegetationAndHairFix;
}  // namespace parts

// The add-on's DllMain: registers it with ReShade and loads its parts in the order given; at unload, unloads them in
// the reverse order, unregisters the add-on (which also drops every event it registered) and tells each part it has
// gone. ReShade unloads its add-ons with the device while the game keeps running (the game creates a device at
// startup only to destroy it again), so a part puts the game's memory back then for a later load to find it as the
// game has it; when the process ends (`process_ending`) that is not needed.
inline BOOL PartsMain(HMODULE module, DWORD reason, LPVOID reserved, std::initializer_list<const PartEntry*> parts) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      for (const PartEntry* entry : parts) {
        if (entry->part != nullptr) entry->part->Locate(module);
        entry->load(module);
      }
      break;
    case DLL_PROCESS_DETACH:
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry)
        if ((*entry)->unload != nullptr) (*entry)->unload();
      reshade::unregister_addon(module);
      for (auto entry = std::rbegin(parts); entry != std::rend(parts); ++entry)
        if ((*entry)->unloaded != nullptr) (*entry)->unloaded(reserved != nullptr);
      break;
  }
  return TRUE;
}

// Whether the key `vk` (a virtual-key code; 0 = none) went down since the last call with the same `was_down`. A key
// counts only while the game's window is in front and neither Alt nor Ctrl is held (Alt+F4 closes the game).
inline bool KeyPressed(int vk, bool& was_down) {
  if (vk == 0) return false;
  const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
  const bool pressed = down && !was_down;
  was_down = down;
  if (!pressed || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0)
    return false;
  DWORD process = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &process);
  return process == GetCurrentProcessId();
}

}  // namespace ff7r
