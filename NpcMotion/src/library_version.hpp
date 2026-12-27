// SPDX-License-Identifier: MIT
// The version of an NVIDIA library in the process: what it has (a DLSS model, a Streamline option) goes by it.
#pragma once

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <initializer_list>
#include <string>
#include <vector>

#pragma comment(lib, "version")

namespace npcmotion {

// 310.3.0.0 -> PackVersion(310, 3, 0, 0). 0 = not known.
constexpr uint64_t PackVersion(uint64_t major, uint64_t minor, uint64_t build, uint64_t revision) {
  return major << 48 | minor << 32 | build << 16 | revision;
}

inline std::string VersionText(uint64_t version) {
  char text[32];
  snprintf(text, sizeof(text), "%u.%u.%u.%u", static_cast<unsigned>(version >> 48),
           static_cast<unsigned>(version >> 32 & 0xFFFF), static_cast<unsigned>(version >> 16 & 0xFFFF),
           static_cast<unsigned>(version & 0xFFFF));
  return text;
}

// A file's version stamp (its VS_FIXEDFILEINFO); 0 without one.
inline uint64_t FileVersion(const wchar_t* path) {
  DWORD ignored = 0;
  const DWORD size = GetFileVersionInfoSizeW(path, &ignored);
  std::vector<uint8_t> info(size);
  VS_FIXEDFILEINFO* fixed = nullptr;
  UINT fixed_size = 0;
  if (size == 0 || !GetFileVersionInfoW(path, 0, size, info.data()) ||
      !VerQueryValueW(info.data(), L"\\", reinterpret_cast<void**>(&fixed), &fixed_size) || fixed == nullptr ||
      fixed_size < sizeof(VS_FIXEDFILEINFO))
    return 0;
  return PackVersion(HIWORD(fixed->dwFileVersionMS), LOWORD(fixed->dwFileVersionMS), HIWORD(fixed->dwFileVersionLS),
                     LOWORD(fixed->dwFileVersionLS));
}

inline uint64_t ModuleVersion(const wchar_t* module_name) {
  const HMODULE module = GetModuleHandleW(module_name);
  wchar_t path[MAX_PATH] = {};
  if (module == nullptr || GetModuleFileNameW(module, path, MAX_PATH) == 0) return 0;
  return FileVersion(path);
}

// The library of a DLSS feature NGX loaded into the process, with its version: the game's own copy, the driver's
// built-in one or a model NGX fetched over the air (its own file name: a .bin under ...\NGX\models\<feature>), told
// apart by path. `parts` are what its path has, in lower case. The version is 0 while none is loaded or two of other
// versions are.
struct LoadedLibrary {
  std::string text;
  uint64_t version = 0;
};
// (with the backslash, "dlss" is not "dlssd" or "dlssg")
constexpr std::initializer_list<const wchar_t*> kSuperResolutionFiles = {L"nvngx_dlss.dll", L"\\models\\dlss\\"};
constexpr std::initializer_list<const wchar_t*> kRayReconstructionFiles = {L"dlssd"};

inline LoadedLibrary FindLoadedLibrary(std::initializer_list<const wchar_t*> parts) {
  LoadedLibrary loaded;
  bool versions_differ = false;
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snapshot == INVALID_HANDLE_VALUE) return {"(the process's modules could not be listed)", 0};
  MODULEENTRY32W entry = {sizeof(entry)};
  for (BOOL more = Module32FirstW(snapshot, &entry); more; more = Module32NextW(snapshot, &entry)) {
    const std::wstring path = entry.szExePath;
    std::wstring lower = path;
    for (wchar_t& c : lower) c = static_cast<wchar_t>(towlower(c));
    bool matches = false;
    for (const wchar_t* part : parts) matches = matches || lower.find(part) != std::wstring::npos;
    if (!matches) continue;
    const uint64_t version = FileVersion(path.c_str());
    if (version != 0) {
      if (loaded.version != 0 && loaded.version != version) versions_differ = true;
      loaded.version = version;
    }
    if (!loaded.text.empty()) loaded.text += "; ";
    for (const wchar_t c : path) loaded.text += c < 128 ? static_cast<char>(c) : '?';
    loaded.text += " (" + (version != 0 ? VersionText(version) : std::string("version unknown")) + ")";
  }
  CloseHandle(snapshot);
  if (versions_differ) loaded.version = 0;
  if (loaded.text.empty()) loaded.text = "(no such library among the process's modules)";
  return loaded;
}

}  // namespace npcmotion
