// Each part's log lines, settings and keys (docs/one-addon.md, steps 3b and 3c): what every one of our add-ons does the
// same way, for any of a part's files (common/addon.hpp, the add-on's DllMain, includes it too).
// SPDX-License-Identifier: MIT
#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <reshade.hpp>
#include <string>

#include "common/background.hpp"
#include "common/ini_float.hpp"

namespace ff7r {

// One part's log lines and settings. Each part keeps one for its code (`g_part`); PartsMain points it at the add-on
// file as the add-on loads. Its settings are FF7Rebirth<Name>.ini next to the add-on, section [<Name>], and its log
// lines' prefix "[<Name>] ", unless it names a section and prefix of its own (Ray Tracing's, as its ini and tools have
// them). In the combined add-on (CombinedMain) every part's settings are FF7RebirthMods.ini, each in its section.
struct Part {
  explicit Part(const char* name, const char* own_section = nullptr, const char* own_tag = nullptr)
      : tag(own_tag != nullptr ? own_tag : std::string("[") + name + "] "),
        section(Wide(own_section != nullptr ? own_section : name)),
        file(L"FF7Rebirth" + Wide(name) + L".ini") {}

  std::string tag;               // the log lines' prefix
  std::wstring section;          // the settings' section
  std::wstring file;             // the settings' file name
  std::filesystem::path folder;  // the add-on file's folder
  std::filesystem::path ini;     // the settings: `file` in that folder
  std::filesystem::path files;   // the add-on's own folder of files next to it, named as the settings' file
                                 // (FF7RebirthNpcMotion\, FF7RebirthMods\): its dxcompiler.dll

  // The part is in the add-on file `module`.
  void Locate(HMODULE module) {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(module, path, MAX_PATH);
    folder = std::filesystem::path(path).parent_path();
    ini = folder / file;
    files = folder / std::filesystem::path(file).stem();
  }

  // A line for ReShade's log, written by the add-on's background thread while a device lives (the game's threads do
  // not wait for the disk: common/background.hpp), so its time in the log is its write's, a moment after the call.
  void Log(reshade::log::level level, const std::string& message) const {
    Background().Post([level, line = tag + message] { reshade::log::message(level, line.c_str()); });
  }

  int ReadIniInt(const wchar_t* key, int fallback) const {
    return static_cast<int>(GetPrivateProfileIntW(section.c_str(), key, fallback, ini.c_str()));
  }

  void WriteIniInt(const wchar_t* key, int value) const { WriteIniString(key, std::to_wstring(value).c_str()); }

  // `fallback` when the key is missing (at most 2047 characters read).
  std::wstring ReadIniString(const wchar_t* key, const wchar_t* fallback) const {
    std::wstring text(2048, L'\0');
    text.resize(GetPrivateProfileStringW(section.c_str(), key, fallback, text.data(), 2048, ini.c_str()));
    return text;
  }

  // Migration runs synchronously during process attach. The completion marker
  // must depend on the result of each write, never on queue acceptance.
  bool WriteMigrationKey(const wchar_t* key, const wchar_t* value) const {
    return Persist(section.c_str(), key, value, ini.c_str());
  }

  // Before device startup Save runs synchronously. During play
  // only the newest pending value for a given file, section and key needs writing.
  void WriteIniString(const wchar_t* key, const wchar_t* value) const {
    auto id = ini.wstring() + L"\n" + section + L"\n" + key;
    Background().Save(std::move(id),
                      [section = section, ini = ini.wstring(), key = std::wstring(key), value = std::wstring(value)] {
                        if (!Persist(section.c_str(), key.c_str(), value.c_str(), ini.c_str()))
                          reshade::log::message(reshade::log::level::warning, "Could not save add-on settings");
                      });
  }

  // Accept one finite number surrounded by optional whitespace. Comments belong on their own lines.
  float ReadIniFloat(const wchar_t* key, float fallback) const {
    wchar_t text[128] = {};
    const auto length = GetPrivateProfileStringW(section.c_str(), key, L"", text, 128, ini.c_str());
    return ParseIniFloat(text, length, fallback);
  }

  // With two decimals.
  void WriteIniFloat(const wchar_t* key, float value) const {
    wchar_t text[32];
    swprintf(text, 32, L"%.2f", value);
    WriteIniString(key, text);
  }

 private:
  static bool Persist(const wchar_t* section, const wchar_t* key, const wchar_t* value, const wchar_t* ini) {
    return WritePrivateProfileStringW(section, key, value, ini) != FALSE;
  }

  static std::wstring Wide(const char* text) { return std::wstring(text, text + strlen(text)); }
};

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
